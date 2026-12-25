/* TuxFS - working with vaults that are kept in one file.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Such a file is unpacked to a working copy when the vault is unlocked, and
 * written anew when it is locked and something changed. Everything in the
 * working copy is as encrypted as in the file. It is only removed after the file
 * is complete; if that fails or the program ends before, it is still there the
 * next time and the changes go into the file then.
 *
 * Next to the working copy ID there are ID.ini with what is known about it, without
 * which it does not count, and ID.lock, which is locked while it is in use. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

static char *copy_path(const char *id, const char *suffix)
{
    g_autofree char *state = state_path();
    g_autofree char *dir = g_build_filename(state, "unpacked", NULL);
    g_autofree char *name = g_strconcat(id, suffix, NULL);
    g_mkdir_with_parents(dir, 0700);
    return g_build_filename(dir, name, NULL);
}

char *packed_dir(const char *id)
{
    return copy_path(id, "");
}

/* ---- one user at a time ------------------------------------------------------------- */

/* Another TuxFS, in another session of the same user, must not touch a working copy that
 * is in use here. id -> descriptor of its lock file */
static GHashTable *held;
static GMutex held_lock;

static bool hold(const char *id, GError **error)
{
    g_autofree char *path = copy_path(id, ".lock");
    bool ok = true;
    g_mutex_lock(&held_lock);
    if (!held)
        held = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    if (!g_hash_table_contains(held, id)) {
        int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY,
                                "This vault is open in another session of yours.");
            close(fd);
            ok = false;
        } else if (fd >= 0) {
            g_hash_table_insert(held, g_strdup(id), GINT_TO_POINTER(fd));
        }
    }
    g_mutex_unlock(&held_lock);
    return ok;
}

static void let_go(const char *id)
{
    gpointer fd;
    g_mutex_lock(&held_lock);
    if (held && g_hash_table_lookup_extended(held, id, NULL, &fd)) {
        close(GPOINTER_TO_INT(fd));
        g_hash_table_remove(held, id);
    }
    g_mutex_unlock(&held_lock);
}

/* ---- what the working copy was like ------------------------------------------------ */

static int by_name(gconstpointer a, gconstpointer b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void add_tree(GChecksum *sum, const char *path)
{
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(path, 0, NULL);
    for (const char *name; d && (name = g_dir_read_name(d));)
        g_ptr_array_add(names, g_strdup(name));
    if (d)
        g_dir_close(d);
    g_ptr_array_sort(names, by_name);
    for (guint i = 0; i < names->len; i++) {
        g_autofree char *p = g_build_filename(path, names->pdata[i], NULL);
        GStatBuf st;
        if (g_lstat(p, &st))
            continue;
        bool folder = S_ISDIR(st.st_mode);
        /* The time of the last change is what nobody can set. */
        g_autofree char *line = g_strdup_printf(
            "%s %o %" G_GUINT64_FORMAT " %" G_GINT64_FORMAT " %" G_GINT64_FORMAT
            ".%09ld %" G_GINT64_FORMAT ".%09ld\n",
            (char *)names->pdata[i], st.st_mode, folder ? 0 : (guint64)st.st_ino,
            folder ? 0 : (gint64)st.st_size, folder ? 0 : (gint64)st.st_mtim.tv_sec,
            folder ? 0 : st.st_mtim.tv_nsec, folder ? 0 : (gint64)st.st_ctim.tv_sec,
            folder ? 0 : st.st_ctim.tv_nsec);
        g_checksum_update(sum, (const guchar *)line, -1);
        if (folder)
            add_tree(sum, p);
    }
    g_checksum_update(sum, (const guchar *)"..\n", 3);
}

static char *fingerprint(const char *dir)
{
    g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
    add_tree(sum, dir);
    return g_strdup(g_checksum_get_string(sum));
}

/* What is known about a working copy. */
typedef struct {
    char     *tree;                 /* fingerprint from when it was unpacked */
    char     *boot;                 /* the start of the computer it is from, until it has
                                     * reached the disk; then "" */
    PackStamp file;
    int       repair;
    bool      damaged;              /* the file has more damage than could be repaired */
    bool      open;                 /* the vault was not locked properly (yet) */
} Copy;

static GMutex ini_lock;

static char *this_boot(void)
{
    char *id = NULL;
    if (!g_file_get_contents("/proc/sys/kernel/random/boot_id", &id, NULL, NULL))
        return g_strdup("unknown");
    return g_strstrip(id);
}

static bool copy_load(const char *id, Copy *c)
{
    static const char g[] = "unpacked";
    g_autofree char *path = copy_path(id, ".ini"), *dir = packed_dir(id), *stamp = NULL;
    g_autoptr(GKeyFile) kf = g_key_file_new();
    *c = (Copy){0};
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR) ||
        !g_key_file_load_from_file(kf, path, 0, NULL))
        return false;
    c->tree = g_key_file_get_string(kf, g, "tree", NULL);
    c->boot = g_key_file_get_string(kf, g, "boot", NULL);
    c->repair = g_key_file_get_integer(kf, g, "repair", NULL);
    c->damaged = g_key_file_get_boolean(kf, g, "damaged", NULL);
    c->open = g_key_file_get_boolean(kf, g, "open", NULL);
    stamp = g_key_file_get_string(kf, g, "file", NULL);
    long nsec = 0;
    bool ok = c->tree && stamp &&
              sscanf(stamp, "%" G_GINT64_FORMAT " %" G_GINT64_FORMAT ".%ld", &c->file.size,
                     &c->file.sec, &nsec) == 3;
    c->file.nsec = nsec;
    return ok;
}

static bool copy_save(const char *id, const Copy *c, GError **error)
{
    static const char g[] = "unpacked";
    g_autofree char *path = copy_path(id, ".ini");
    g_autofree char *stamp =
        g_strdup_printf("%" G_GINT64_FORMAT " %" G_GINT64_FORMAT ".%09ld", c->file.size,
                        c->file.sec, (long)c->file.nsec);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, g, "tree", c->tree);
    g_key_file_set_string(kf, g, "boot", c->boot ? c->boot : "");
    g_key_file_set_string(kf, g, "file", stamp);
    g_key_file_set_integer(kf, g, "repair", c->repair);
    g_key_file_set_boolean(kf, g, "damaged", c->damaged);
    g_key_file_set_boolean(kf, g, "open", c->open);
    /* Not by GLib's function: that leaves files under ever new names in a crash. */
    g_autofree char *temp = copy_path(id, ".ini.part");
    g_autofree char *text = g_key_file_to_data(kf, NULL, NULL);
    FILE *f = fopen(temp, "we");
    bool ok = f && fputs(text, f) >= 0 && !fflush(f) && !fsync(fileno(f));
    int e = errno;
    if (f && fclose(f) && ok) {
        ok = false;
        e = errno;
    }
    if (ok && rename(temp, path)) {
        ok = false;
        e = errno;
    }
    if (!ok)
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(e),
                    "The vault cannot be unpacked: %s.", g_strerror(e));
    return ok;
}

static void copy_clear(Copy *c)
{
    g_free(c->tree);
    g_free(c->boot);
    *c = (Copy){0};
}

/* Without the power going off in between, all is there that was written. */
static bool copy_reliable(const Copy *c)
{
    g_autofree char *boot = this_boot();
    return !c->boot || !*c->boot || g_str_equal(c->boot, boot);
}

static bool copy_changed(const char *id, const Copy *c)
{
    g_autofree char *dir = packed_dir(id), *tree = fingerprint(dir);
    return !g_str_equal(tree, c->tree);
}

typedef struct {
    char *id, *tree;
    int   fd;
} Settle;

/* Unpacking a large vault takes long enough. It does not wait for the disk, too: this
 * does. If the power goes off before, the working copy is not to be trusted. */
static gpointer settle(gpointer data)
{
    Settle *s = data;
    Copy c;
    bool ok = !syncfs(s->fd);
    g_mutex_lock(&ini_lock);
    if (ok && copy_load(s->id, &c) && g_str_equal(c.tree, s->tree)) {
        g_clear_pointer(&c.boot, g_free);
        copy_save(s->id, &c, NULL);
        copy_clear(&c);
    }
    g_mutex_unlock(&ini_lock);
    close(s->fd);
    g_free(s->id);
    g_free(s->tree);
    g_free(s);
    return NULL;
}

static bool copy_begin(const char *id, const PackFound *found, int repair, GError **error)
{
    g_autofree char *dir = packed_dir(id);
    Copy c = {fingerprint(dir), this_boot(), found->stamp, repair, found->damaged, true};
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    g_mutex_lock(&ini_lock);
    bool ok = copy_save(id, &c, error);
    g_mutex_unlock(&ini_lock);
    if (ok && fd >= 0) {
        Settle *s = g_new(Settle, 1);
        *s = (Settle){g_strdup(id), g_strdup(c.tree), fd};
        g_thread_unref(g_thread_new("settle", settle, s));
    } else if (fd >= 0) {
        close(fd);
    }
    copy_clear(&c);
    return ok;
}

void packed_closed(const char *id)
{
    Copy c;
    g_mutex_lock(&ini_lock);
    if (copy_load(id, &c)) {
        c.open = false;
        copy_save(id, &c, NULL);
    }
    copy_clear(&c);
    g_mutex_unlock(&ini_lock);
}

void packed_discard(const char *id)
{
    g_autofree char *dir = packed_dir(id), *ini = copy_path(id, ".ini");
    g_autofree char *part = copy_path(id, ".part"), *temp = copy_path(id, ".ini.part");
    /* First what makes it count. */
    g_mutex_lock(&ini_lock);
    g_unlink(ini);
    g_unlink(temp);
    g_mutex_unlock(&ini_lock);
    pack_remove_tree(dir);
    pack_remove_tree(part);
}

PackedState packed_state(const char *id, VaultType type)
{
    Copy c;
    PackedState r = PACKED_NOTHING;
    if (copy_load(id, &c) && !c.damaged && copy_reliable(&c) && copy_changed(id, &c))
        /* If CryFS was interrupted while it wrote, that has to be completed first, which
         * takes the key. */
        r = c.open && type == VAULT_CRYFS ? PACKED_UNFINISHED : PACKED_WAITING;
    copy_clear(&c);
    return r;
}

/* ---- the two ways -------------------------------------------------------------------- */

bool packed_finish(const char *file, const char *id, const char *name, int repair,
                   const Progress *p, char **notice, GError **error)
{
    g_autofree char *dir = packed_dir(id), *stored = NULL;
    Copy c;
    if (!hold(id, error))
        return false;
    bool have = copy_load(id, &c);
    /* What is left of a damaged file was only opened for reading. */
    bool write = have && !c.damaged && copy_reliable(&c) &&
                 (repair != c.repair || copy_changed(id, &c));
    bool ok = !write || pack_create(dir, file, name, repair, &c.file, &stored, p, error);
    copy_clear(&c);
    g_autofree char *real = realpath(file, NULL);
    if (ok && stored && notice && real && !g_str_equal(stored, real) &&
        !g_str_equal(stored, file)) {
        g_autofree char *base = g_path_get_basename(stored);
        *notice = g_strdup_printf(
            "The file of this vault was changed by something else in the meantime. So that "
            "nothing gets lost, your version is now next to it, as “%s”.", base);
    }
    if (ok && have)
        packed_discard(id);
    let_go(id);
    return ok;
}

void packed_remove(char *dir)
{
    pack_remove_tree(dir);
    g_free(dir);
}

char *packed_new_place(void)
{
    g_autofree char *id = g_uuid_string_random();
    return copy_path(id, ".new");
}

char *packed_config(const char *file, const char *id, GError **error)
{
    char *dir = copy_path(id, ".config");
    pack_remove_tree(dir);
    if (g_mkdir(dir, 0700))
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "The vault cannot be unpacked: %s.", g_strerror(errno));
    else if (pack_extract_config(file, dir, error))
        return dir;
    packed_remove(dir);
    return NULL;
}

static bool check_secret(const char *file, const char *id, const VaultSecret *secret,
                         VaultKey *key, GError **error)
{
    char *dir = packed_config(file, id, error);
    bool ok = dir && vault_derive_key(dir, secret, key, error);
    if (dir)
        packed_remove(dir);
    return ok;
}

static const char *what_was_found(const PackFound *f)
{
    const RepairReport *r = f->repair;
    if (f->damaged || (r && r->hopeless))
        return "This file is damaged, and some of the vault may be missing. It is open for "
               "reading only, so that the file stays as it is. If you have no better copy "
               "of it, export what is still there.";
    if (!r)
        return NULL;
    if (r->damaged)
        return r->fixed ? "The file was damaged. Its repair data brought everything back."
                        : "The file is damaged. It could not be repaired because it is "
                          "write-protected.";
    return r->renewed ? "The repair data in the file was damaged and was made anew. The "
                        "vault itself is in order."
                      : "The repair data in the file is damaged, but the vault itself is in "
                        "order.";
}

/* Goes on with what an earlier session left. */
static bool take_up(const char *file, const char *id, const char *name, const Progress *p,
                    bool *usable, char **notice, GError **error)
{
    PackStamp now;
    Copy c;
    bool ok = true;
    *usable = false;
    if (copy_load(id, &c)) {
        bool changed = !c.damaged && copy_changed(id, &c);
        bool same = pack_stamp(file, &now) && now.size == c.file.size &&
                    now.sec == c.file.sec && now.nsec == c.file.nsec;
        if (!copy_reliable(&c)) {
            if (changed && notice)
                *notice = g_strdup("The computer went off right after this vault was "
                                   "unlocked last time. If you changed something in those "
                                   "seconds, that is lost.");
        } else if (same && !c.damaged) {
            *usable = true;
            if (changed && notice)
                *notice = g_strdup("There were changes from last time that had not made it "
                                   "into the file. They are here, and will be in the file "
                                   "once the vault is locked.");
        } else if (changed) {
            ok = packed_finish(file, id, name, c.repair, p, notice, error) &&
                 hold(id, error);
        }
    }
    copy_clear(&c);
    return ok;
}

static bool prepare(const char *file, const char *id, const char *name,
                    const VaultSecret *secret, VaultKey *key, const Progress *p,
                    bool *damaged, char **notice, GError **error)
{
    g_autofree char *dir = packed_dir(id);
    bool usable;
    if (!take_up(file, id, name, p, &usable, notice, error))
        return false;
    if (usable)
        return !secret || vault_derive_key(dir, secret, key, error);
    /* A damaged config would look like a wrong password. */
    GError *e = NULL;
    bool ok = !secret || check_secret(file, id, secret, key, &e);
    if (!ok && (!g_error_matches(e, VAULT_ERROR, VAULT_ERROR_CONFIG) ||
                pack_repair_percent(file) <= 0)) {
        g_propagate_error(error, e);
        return false;
    }
    g_clear_error(&e);
    PackFound found;
    packed_discard(id);
    if (!pack_extract(file, dir, p, &found, error))
        return false;
    const char *text = what_was_found(&found);
    *damaged = found.damaged || (found.repair && found.repair->hopeless);
    found.damaged = *damaged;
    ok = (ok || vault_derive_key(dir, secret, key, error)) &&
         copy_begin(id, &found, pack_repair_percent(file), error);
    if (!ok)
        packed_discard(id);
    if (ok && text && notice) {
        g_free(*notice);
        *notice = g_strdup(text);
    }
    pack_found_clear(&found);
    return ok;
}

bool packed_prepare(const char *file, const char *id, const char *name,
                    const VaultSecret *secret, VaultKey *key, const Progress *p,
                    bool *damaged, char **notice, GError **error)
{
    *damaged = false;
    if (!hold(id, error))
        return false;
    bool ok = prepare(file, id, name, secret, key, p, damaged, notice, error);
    if (!ok)
        let_go(id);
    return ok;
}
