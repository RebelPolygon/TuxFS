/* TuxFS - long-running work on files, in a thread of its own.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "ops.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "crypto.h"
#include "drive.h"

#define CHUNK           (1 << 20)
#define ITEM            (16 << 10)      /* what the smallest file takes on the drive, roughly */
#define MOVE_BATCH      (G_GUINT64_CONSTANT(256) << 20)
#define WIPE_PASSES     2       /* as DroidFS */
#define MAX_ERRORS      200

/* Something that an import has copied, as it was then. */
typedef struct {
    char           *path;
    mode_t          mode;
    dev_t           dev;
    ino_t           ino;
    off_t           size;
    struct timespec changed;
    bool            gone;           /* wiped */
} Original;

typedef struct {
    dev_t dev;
    ino_t ino;
} Place;

struct Op {
    OpKind      kind;
    Vault      *from, *to;
    char      **paths;
    char       *dest;
    OpCallbacks cb;
    GThread    *thread;
    uint8_t    *buf;
    gint        cancelled;
    OpAnswer    all_files, all_folders;
    bool        have_all_files, have_all_folders;
    GPtrArray  *errors;
    GPtrArray  *originals;      /* of Original; what is in a folder comes before it */
    Place      *avoid;
    guint       n_avoid;
    char       *first_result;
    void      (*work)(const Progress *p, gpointer data);
    gpointer    work_data;
    Drive      *drive;          /* where it writes to, or NULL */
    bool        cut_short;      /* something is missing because it was cancelled */
    GMutex      lock;           /* protects the rest */
    OpProgress  progress;
};

static bool stopped(Op *op)
{
    return g_atomic_int_get(&op->cancelled);
}

static void failed(Op *op, const char *path, int r)
{
    if (r == -ECANCELED)
        return;
    if (op->errors->len < MAX_ERRORS)
        g_ptr_array_add(op->errors,
                        g_strdup_printf("%s: %s", path, g_strerror(-r)));
}

/* ---- what belongs to open vaults, and what was imported ------------------- */

static bool belongs_to_vault(const Op *op, const struct stat *st)
{
    for (guint i = 0; i < op->n_avoid; i++)
        if (op->avoid[i].dev == st->st_dev && op->avoid[i].ino == st->st_ino)
            return true;
    return false;
}

/* The same for something further up. path must not contain links. */
static bool within_vault(const Op *op, const char *path)
{
    g_autofree char *p = g_strdup(path);
    for (;;) {
        struct stat st;
        if (!lstat(p, &st) && belongs_to_vault(op, &st))
            return true;
        if (!strcmp(p, "/") || !strcmp(p, "."))
            return false;
        char *up = g_path_get_dirname(p);
        g_free(p);
        p = up;
    }
}

static void left_out(Op *op, const char *path)
{
    if (op->errors->len < MAX_ERRORS)
        g_ptr_array_add(op->errors, g_strdup_printf(
            "%s: this belongs to a vault that is open, so it was left out", path));
}

static void original_free(gpointer data)
{
    Original *o = data;
    g_free(o->path);
    g_free(o);
}

static void remember(Op *op, const char *path, const struct stat *st)
{
    if (op->from || op->kind != OP_COPY)
        return;
    Original *o = g_new0(Original, 1);
    o->path = g_strdup(path);
    o->mode = st->st_mode;
    o->dev = st->st_dev;
    o->ino = st->st_ino;
    o->size = st->st_size;
    o->changed = st->st_mtim;
    g_ptr_array_add(op->originals, o);
}

static bool unchanged(const Original *o, const struct stat *st)
{
    return o->dev == st->st_dev && o->ino == st->st_ino &&
           (o->mode & S_IFMT) == (st->st_mode & S_IFMT) && o->size == st->st_size &&
           o->changed.tv_sec == st->st_mtim.tv_sec &&
           o->changed.tv_nsec == st->st_mtim.tv_nsec;
}

static void working_on(Op *op, const char *path)
{
    g_mutex_lock(&op->lock);
    g_free(op->progress.current);
    op->progress.current = g_strdup(path);
    g_mutex_unlock(&op->lock);
}

static void advance(Op *op, guint items, guint64 bytes)
{
    g_mutex_lock(&op->lock);
    op->progress.items_done += items;
    op->progress.bytes_done += bytes;
    g_mutex_unlock(&op->lock);
    drive_wrote(op->drive, bytes + items * ITEM);
}

/* ---- one interface to vaults and to the computer's own files ------------- */

typedef struct {
    VaultFile *vf;
    int        fd;
} File;

static int side_stat(Vault *v, const char *p, struct stat *st)
{
    return v ? vault_stat(v, p, st) : lstat(p, st) ? -errno : 0;
}

/* Elements are VaultEntry*, for the computer's files without sizes. */
static int side_list(Vault *v, const char *p, bool stats, GPtrArray **out)
{
    if (v)
        return vault_list(v, p, stats, out);
    DIR *d = opendir(p);
    *out = NULL;
    if (!d)
        return -errno;
    *out = g_ptr_array_new_with_free_func((GDestroyNotify)vault_entry_free);
    for (struct dirent *de; (de = readdir(d));) {
        if (g_str_equal(de->d_name, ".") || g_str_equal(de->d_name, ".."))
            continue;
        VaultEntry *e = g_new0(VaultEntry, 1);
        e->name = g_strdup(de->d_name);
        if (fstatat(dirfd(d), de->d_name, &e->st, AT_SYMLINK_NOFOLLOW))
            vault_entry_free(e);
        else
            g_ptr_array_add(*out, e);
    }
    closedir(d);
    return 0;
}

static int side_mkdir(Vault *v, const char *p, mode_t mode)
{
    return v ? vault_mkdir(v, p, mode) : mkdir(p, mode) ? -errno : 0;
}

static int side_unlink(Vault *v, const char *p)
{
    return v ? vault_unlink(v, p) : unlink(p) ? -errno : 0;
}

static int side_rename(Vault *v, const char *a, const char *b)
{
    return v ? vault_rename(v, a, b, 0) : rename(a, b) ? -errno : 0;
}

static int side_open(Vault *v, const char *p, int flags, mode_t mode, File *f)
{
    f->vf = NULL;
    f->fd = -1;
    if (v)
        return vault_file_open(v, p, flags, mode, &f->vf);
    f->fd = open(p, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, mode);
    return f->fd < 0 ? -errno : 0;
}

static ssize_t side_read(File *f, void *buf, size_t n, off_t off)
{
    if (f->vf)
        return vault_file_read(f->vf, buf, n, off);
    ssize_t r;
    do
        r = pread(f->fd, buf, n, off);
    while (r < 0 && errno == EINTR);
    return r < 0 ? -errno : r;
}

static int side_write(File *f, const uint8_t *buf, size_t n, off_t off)
{
    while (n) {
        ssize_t r = f->vf ? vault_file_write(f->vf, buf, n, off)
                          : pwrite(f->fd, buf, n, off);
        if (r < 0 && !f->vf) {
            if (errno == EINTR)
                continue;
            r = -errno;
        }
        if (r <= 0)
            return r ? (int)r : -EIO;
        buf += r;
        off += r;
        n -= (size_t)r;
    }
    return 0;
}

static int side_close(File *f)
{
    int r = f->vf ? vault_file_close(f->vf)
            : f->fd >= 0 && close(f->fd) ? -errno : 0;
    f->vf = NULL;
    f->fd = -1;
    return r;
}

static int side_copy_link(Vault *from, const char *a, Vault *to, const char *b)
{
    g_autofree char *target = NULL;
    int r = 0;
    if (from) {
        r = vault_readlink(from, a, &target);
    } else if (!(target = g_file_read_link(a, NULL))) {
        r = -EIO;
    }
    if (r)
        return r;
    return to ? vault_symlink(to, target, b) : symlink(target, b) ? -errno : 0;
}

static void side_times(Vault *v, const char *p, const struct stat *st)
{
    struct timespec ts[2] = {st->st_atim, st->st_mtim};
    if (v)
        vault_utimens(v, p, ts);
    else
        utimensat(AT_FDCWD, p, ts, AT_SYMLINK_NOFOLLOW);
}

/* ---- counting -------------------------------------------------------------- */

static void count(Op *op, const char *path, const struct stat *st)
{
    if (stopped(op) || (!op->from && belongs_to_vault(op, st)))
        return;
    g_mutex_lock(&op->lock);
    op->progress.items_total++;
    if (S_ISREG(st->st_mode))
        op->progress.bytes_total += (guint64)st->st_size;
    g_mutex_unlock(&op->lock);
    GPtrArray *l;
    if (!S_ISDIR(st->st_mode) || side_list(op->from, path, true, &l))
        return;
    for (guint i = 0; i < l->len; i++) {
        const VaultEntry *e = l->pdata[i];
        g_autofree char *p = vault_path_join(path, e->name);
        count(op, p, &e->st);
    }
    g_ptr_array_unref(l);
}

/* ---- copying ---------------------------------------------------------------- */

static char *temp_name(const char *dst)
{
    g_autofree char *dir = vault_path_parent(dst);
    g_autofree char *base = g_strdup_printf(".tuxfs-%08x%08x.part",
                                            g_random_int(), g_random_int());
    return vault_path_join(dir, base);
}

/* Goes to a temporary name first, so that neither a cancelled copy nor a crash
 * leaves half a file under the real one. */
static int copy_file(Op *op, const char *src, const char *dst,
                     const struct stat *st)
{
    File in, out;
    struct stat before, after;
    g_autofree char *tmp = temp_name(dst);
    int r = side_open(op->from, src, O_RDONLY, 0, &in);
    if (r)
        return r;
    /* Writable for us while it is being written. */
    r = side_open(op->to, tmp, O_WRONLY | O_CREAT | O_EXCL,
                  (st->st_mode & 0777) | 0600, &out);
    if (r) {
        side_close(&in);
        return r;
    }
    bool known = in.fd >= 0 && !fstat(in.fd, &before);
    for (off_t off = 0; !r;) {
        ssize_t n = stopped(op) ? -ECANCELED : side_read(&in, op->buf, CHUNK, off);
        if (n <= 0) {
            r = (int)n;
            break;
        }
        r = side_write(&out, op->buf, (size_t)n, off);
        off += n;
        advance(op, 0, (guint64)n);
    }
    /* If somebody wrote to it meanwhile, this may be neither the old nor the new
     * state, so the original must not count as imported. */
    known = known && !fstat(in.fd, &after) && before.st_size == after.st_size &&
            before.st_mtim.tv_sec == after.st_mtim.tv_sec &&
            before.st_mtim.tv_nsec == after.st_mtim.tv_nsec;
    side_close(&in);
    int c = side_close(&out);
    r = r ? r : c;
    if (!r && (st->st_mode & 0600) != 0600) {
        if (op->to)
            vault_chmod(op->to, tmp, st->st_mode & 0777);
        else
            chmod(tmp, st->st_mode & 0777);
    }
    if (!r) {
        side_times(op->to, tmp, st);
        r = side_rename(op->to, tmp, dst);
    }
    if (r)
        side_unlink(op->to, tmp);
    else if (known)
        remember(op, src, &after);
    return r;
}

char *op_numbered_name(const char *name, bool folder, int n)
{
    const char *dot = folder ? NULL : strrchr(name, '.');
    if (!dot || dot == name)
        dot = name + strlen(name);
    /* Keep "archive.tar.gz" together. */
    if (dot - name > 4 && *dot && !strncmp(dot - 4, ".tar", 4))
        dot -= 4;
    /* Leave room for the number within the 255 bytes a name may have. */
    int keep = (int)MIN(dot - name, 255 - 16 - (int)MIN(strlen(dot), 60));
    while (keep > 0 && ((guchar)name[keep] & 0xc0) == 0x80)
        keep--;
    return g_strdup_printf("%.*s (%d)%s", keep, name, n, dot);
}

static char *free_name(Op *op, const char *path, bool folder)
{
    g_autofree char *dir = vault_path_parent(path);
    for (int n = 2;; n++) {
        g_autofree char *name =
            op_numbered_name(vault_path_name(path), folder, n);
        char *p = vault_path_join(dir, name);
        struct stat st;
        if (side_stat(op->to, p, &st) || n > 9999)
            return p;
        g_free(p);
    }
}

/* Decides what to do about dst. *dst is replaced if it gets another name;
 * *exists tells whether something is still there afterwards. */
static OpAnswer resolve(Op *op, char **dst, const struct stat *src, bool same,
                        bool nested, bool *exists)
{
    struct stat st;
    *exists = !side_stat(op->to, *dst, &st);
    if (!*exists)
        return OP_ANSWER_REPLACE;
    bool folders = S_ISDIR(src->st_mode) && S_ISDIR(st.st_mode);
    OpAnswer a;
    if (same) {
        a = OP_ANSWER_KEEP_BOTH;    /* pasted where it was copied from */
    } else if (folders && nested) {
        a = OP_ANSWER_REPLACE;      /* part of a merge already agreed to */
    } else if (folders ? op->have_all_folders : op->have_all_files) {
        a = folders ? op->all_folders : op->all_files;
    } else if (op->cb.ask) {
        OpConflict c = {vault_path_name(*dst), folders,
                        folders || (!S_ISDIR(src->st_mode) &&
                                    !S_ISDIR(st.st_mode)),
                        &st, src};
        bool all = false;
        a = op->cb.ask(op, &c, &all, op->cb.data);
        if (all && folders) {
            op->have_all_folders = true;
            op->all_folders = a;
        } else if (all) {
            op->have_all_files = true;
            op->all_files = a;
        }
    } else {
        a = OP_ANSWER_KEEP_BOTH;
    }
    if (a == OP_ANSWER_REPLACE && !folders &&
        (S_ISDIR(src->st_mode) || S_ISDIR(st.st_mode)))
        a = OP_ANSWER_KEEP_BOTH;    /* "for all" does not cover this */
    if (a == OP_ANSWER_CANCEL)
        op_cancel(op);
    if (a == OP_ANSWER_KEEP_BOTH) {
        char *p = free_name(op, *dst, S_ISDIR(src->st_mode));
        g_free(*dst);
        *dst = p;
        *exists = false;
    }
    return a;
}

static bool remove_tree(Op *op, const char *path, mode_t mode, bool progress);

/* Returns whether everything below src arrived. */
static bool copy_tree(Op *op, const char *src, char **dst,
                      const struct stat *st, bool same, bool nested)
{
    bool exists;
    if (stopped(op))
        return false;
    working_on(op, src);
    if (!op->from && belongs_to_vault(op, st)) {
        left_out(op, src);
        return false;
    }
    OpAnswer a = resolve(op, dst, st, same, nested, &exists);
    if (a == OP_ANSWER_SKIP || a == OP_ANSWER_CANCEL)
        return false;
    int r = 0;
    if (S_ISREG(st->st_mode)) {
        r = copy_file(op, src, *dst, st);
    } else if (S_ISLNK(st->st_mode)) {
        g_autofree char *tmp = temp_name(*dst);
        r = side_copy_link(op->from, src, op->to, tmp);
        if (!r) {
            side_times(op->to, tmp, st);
            r = side_rename(op->to, tmp, *dst);
            if (r)
                side_unlink(op->to, tmp);
            else
                remember(op, src, st);
        }
    } else if (S_ISDIR(st->st_mode)) {
        GPtrArray *l = NULL;
        if (!exists)
            r = side_mkdir(op->to, *dst, (st->st_mode & 0777) | 0700);
        if (!r)
            r = side_list(op->from, src, true, &l);
        bool ok = !r;
        for (guint i = 0; l && i < l->len; i++) {
            const VaultEntry *e = l->pdata[i];
            g_autofree char *s = vault_path_join(src, e->name);
            char *d = vault_path_join(*dst, e->name);
            ok &= copy_tree(op, s, &d, &e->st, false, true);
            g_free(d);
        }
        if (l)
            g_ptr_array_unref(l);
        if (r)
            failed(op, src, r);
        if (!exists)
            side_times(op->to, *dst, st);
        if (!r)
            remember(op, src, st);
        advance(op, 1, 0);
        return ok;
    } else {
        r = -EOPNOTSUPP;            /* sockets, devices, pipes */
    }
    if (r)
        failed(op, src, r);
    else
        advance(op, 1, 0);
    return !r;
}

static bool move_within(Op *op, const char *src, char **dst,
                        const struct stat *st, bool nested)
{
    bool exists;
    if (stopped(op))
        return false;
    working_on(op, src);
    if (g_str_equal(src, *dst))
        return true;
    OpAnswer a = resolve(op, dst, st, false, nested, &exists);
    if (a == OP_ANSWER_SKIP || a == OP_ANSWER_CANCEL)
        return false;
    int r = 0;
    if (exists && S_ISDIR(st->st_mode)) {       /* merge */
        GPtrArray *l;
        bool ok = !(r = vault_list(op->from, src, true, &l));
        for (guint i = 0; ok && i < l->len; i++) {
            const VaultEntry *e = l->pdata[i];
            g_autofree char *s = vault_path_join(src, e->name);
            char *d = vault_path_join(*dst, e->name);
            if (!move_within(op, s, &d, &e->st, true))
                r = -ENOTEMPTY;                 /* something stays behind */
            g_free(d);
        }
        if (ok)
            g_ptr_array_unref(l);
        if (!r)
            r = vault_rmdir(op->from, src);
        if (r && r != -ENOTEMPTY)
            failed(op, src, r);
        advance(op, 1, 0);
        return !r;
    }
    r = vault_rename(op->from, src, *dst, 0);
    if (r)
        failed(op, src, r);
    else
        advance(op, 1, 0);
    return !r;
}

/* What arrived in the other vault goes from this one, but not before it is safe there.
 * Otherwise a full disk or a pulled stick could leave it in neither of them. */
static void remove_moved(Op *op, GPtrArray *moved)
{
    int r = moved->len ? vault_sync(op->to) : 0;
    if (r)
        failed(op, "The files were copied, but not moved", r);
    for (guint i = 0; !r && i < moved->len; i++) {
        struct stat st;
        const char *path = moved->pdata[i];
        if (!vault_stat(op->from, path, &st))
            remove_tree(op, path, st.st_mode, false);
    }
    g_ptr_array_set_size(moved, 0);
}

static void copy_or_move(Op *op)
{
    g_autoptr(GPtrArray) moved = g_ptr_array_new_with_free_func(g_free);
    guint64 bytes = 0;
    g_autofree char *target = op->to ? NULL : realpath(op->dest, NULL);
    if (target && within_vault(op, target)) {
        g_ptr_array_add(op->errors, g_strdup_printf(
            "%s: this folder belongs to a vault. Files put there would only be in its "
            "way.", op->dest));
        return;
    }
    for (int i = 0; op->paths[i] && !stopped(op); i++) {
        const char *src = op->paths[i];
        struct stat st;
        /* A link the user picked stands for the file it leads to. */
        int r = op->from ? vault_stat(op->from, src, &st)
                         : stat(src, &st) ? -errno : 0;
        if (r) {
            failed(op, src, r);
            continue;
        }
        g_autofree char *real =
            op->from ? g_strdup(src) : realpath(src, NULL);
        g_autofree char *parent = vault_path_parent(src);
        char *dst = vault_path_join(op->dest, vault_path_name(src));
        bool same = op->from == op->to && g_str_equal(parent, op->dest);
        bool ok = false;
        if (!op->from && real && within_vault(op, real)) {
            left_out(op, src);
        } else if (op->from == op->to && S_ISDIR(st.st_mode) &&
            vault_path_within(op->dest, src)) {
            g_ptr_array_add(op->errors,
                            g_strdup_printf("%s: a folder cannot be put inside "
                                            "itself", src));
        } else if (op->kind == OP_MOVE && op->from && op->from == op->to) {
            ok = move_within(op, src, &dst, &st, false);
        } else {
            ok = copy_tree(op, real ? real : src, &dst, &st, same, false);
            /* The link itself, if it was one: useless once its target is wiped. */
            struct stat link;
            if (ok && !op->from && !lstat(src, &link) && S_ISLNK(link.st_mode))
                remember(op, src, &link);
            if (ok && op->kind == OP_MOVE)
                g_ptr_array_add(moved, g_strdup(src));
            /* Now and then, as both vaults may share a disk without much space. */
            if (op->progress.bytes_done - bytes >= MOVE_BATCH) {
                bytes = op->progress.bytes_done;
                remove_moved(op, moved);
            }
        }
        if (ok && !op->first_result)
            op->first_result = g_steal_pointer(&dst);
        g_free(dst);
    }
    if (op->kind == OP_MOVE)
        remove_moved(op, moved);
}

/* ---- deleting, wiping, checking ---------------------------------------------- */

static bool remove_tree(Op *op, const char *path, mode_t mode, bool progress)
{
    int r = 0;
    bool ok = true;
    if (stopped(op))
        return false;
    if (progress)
        working_on(op, path);
    if (S_ISDIR(mode)) {
        GPtrArray *l;
        struct stat st;
        /* The user has agreed to delete all this, so write protection inside of a
         * vault, where everything is the user's own, is no reason to stop. */
        if (!vault_stat(op->from, path, &st) && (st.st_mode & 0700) != 0700)
            vault_chmod(op->from, path, (st.st_mode & 07777) | 0700);
        r = vault_list(op->from, path, false, &l);
        for (guint i = 0; !r && i < l->len; i++) {
            const VaultEntry *e = l->pdata[i];
            g_autofree char *p = vault_path_join(path, e->name);
            ok &= remove_tree(op, p, e->st.st_mode, progress);
        }
        if (!r)
            g_ptr_array_unref(l);
        if (!r && ok)
            r = vault_rmdir(op->from, path);
    } else {
        r = vault_unlink(op->from, path);
    }
    if (r)
        failed(op, path, r);
    else if (ok && progress)
        advance(op, 1, 0);
    return ok && !r;
}

static int overwrite(Op *op, File *f, off_t size)
{
    int r = 0;
    memset(op->buf, 0, CHUNK);
    for (int pass = 0; !r && pass < WIPE_PASSES; pass++) {
        for (off_t off = 0; !r && off < size;) {
            size_t n = (size_t)MIN(size - off, CHUNK);
            r = stopped(op) ? -ECANCELED : side_write(f, op->buf, n, off);
            off += (off_t)n;
            if (!pass)
                advance(op, 0, n);
        }
        if (!r && fsync(f->fd) && errno != EINVAL)
            r = -errno;
    }
    return r;
}

/* Overwrites with zeros, then deletes, but only what was really imported and is still
 * as it was then. Honest limits: SSDs and copy-on-write filesystems may keep the old
 * data elsewhere, which the UI points out. */
static void wipe_original(Op *op, Original *o)
{
    struct stat st;
    const char *why = NULL;
    int r = 0;
    working_on(op, o->path);
    if (lstat(o->path, &st)) {
        o->gone = errno == ENOENT;
        r = o->gone ? 0 : -errno;
    } else if (S_ISDIR(o->mode)) {
        /* What was not imported is still in there. */
        o->gone = S_ISDIR(st.st_mode) && !rmdir(o->path);
    } else if (S_ISLNK(o->mode)) {
        /* Links within a folder, and picked ones that lead nowhere by now. */
        struct stat target;
        if (unchanged(o, &st) && stat(o->path, &target))
            o->gone = !unlink(o->path);
    } else if (!unchanged(o, &st)) {
        why = "it has changed since it was imported, so it was left alone";
    } else if (st.st_nlink > 1) {
        /* Under another name, which was not imported, the content has to stay. */
        o->gone = !unlink(o->path);
        r = o->gone ? 0 : -errno;
        why = "it exists under another name too, so only this name was removed";
    } else {
        File f;
        r = side_open(NULL, o->path, O_WRONLY, 0, &f);
        if (!r && (fstat(f.fd, &st) || !unchanged(o, &st) || st.st_nlink > 1))
            why = "it has changed since it was imported, so it was left alone";
        else if (!r && !(r = overwrite(op, &f, st.st_size)))
            o->gone = !unlink(o->path);
        if (!r && !why && !o->gone)
            r = -errno;
        side_close(&f);
    }
    if (why && op->errors->len < MAX_ERRORS)
        g_ptr_array_add(op->errors, g_strdup_printf("%s: %s", o->path, why));
    if (r)
        failed(op, o->path, r);
    else if (o->gone)
        advance(op, 1, 0);
}

static void check_tree(Op *op, const char *path, const struct stat *st)
{
    int r = 0;
    if (stopped(op))
        return;
    working_on(op, path);
    if (S_ISDIR(st->st_mode)) {
        GPtrArray *l;
        guint before = vault_damage_count(op->from);
        r = vault_list(op->from, path, true, &l);
        /* Names that do not decrypt are left out of the list, but reported. */
        if (!r && vault_damage_count(op->from) > before) {
            g_autofree char *what = vault_last_damage(op->from);
            g_ptr_array_add(op->errors, g_strdup(what));
        }
        for (guint i = 0; !r && i < l->len; i++) {
            const VaultEntry *e = l->pdata[i];
            g_autofree char *p = vault_path_join(path, e->name);
            struct stat now;
            int s = vault_stat(op->from, p, &now);
            if (s)
                failed(op, p, s);
            else
                check_tree(op, p, &now);
        }
        if (!r)
            g_ptr_array_unref(l);
    } else if (S_ISREG(st->st_mode)) {
        File f;
        off_t off = 0;
        r = side_open(op->from, path, O_RDONLY, 0, &f);
        while (!r) {
            ssize_t n = stopped(op) ? -ECANCELED
                                    : side_read(&f, op->buf, CHUNK, off);
            if (n <= 0) {
                r = (int)n;
                break;
            }
            off += n;
            advance(op, 0, (guint64)n);
        }
        side_close(&f);
        if (!r && off != st->st_size)
            r = -EIO;
    } else if (S_ISLNK(st->st_mode)) {
        g_autofree char *target = NULL;
        r = vault_readlink(op->from, path, &target);
    }
    if (r)
        failed(op, path, r);
    advance(op, 1, 0);
}

static gpointer run(gpointer data)
{
    Op *op = data;
    /* Moving within a vault is quick and does not touch the content. */
    bool rename_only = op->kind == OP_MOVE && op->from && op->from == op->to;
    op->buf = g_malloc(CHUNK);
    for (guint i = 0; op->kind == OP_WIPE && i < op->originals->len; i++) {
        const Original *o = op->originals->pdata[i];
        op->progress.items_total++;
        op->progress.bytes_total += S_ISREG(o->mode) ? (guint64)o->size : 0;
    }
    for (int i = 0; op->paths && op->paths[i] && !stopped(op); i++) {
        struct stat st;
        if (rename_only)
            op->progress.items_total++;
        else if (!(op->from ? vault_stat(op->from, op->paths[i], &st)
                            : stat(op->paths[i], &st) ? -errno : 0))
            count(op, op->paths[i], &st);
    }
    g_mutex_lock(&op->lock);
    op->progress.counting = false;
    g_mutex_unlock(&op->lock);

    if ((op->kind == OP_MOVE || op->kind == OP_DELETE || op->kind == OP_CHECK) &&
        (!op->from || (op->kind == OP_MOVE && !op->to)))
        g_ptr_array_add(op->errors, g_strdup("The vault is locked"));
    else if (op->kind == OP_COPY || op->kind == OP_MOVE)
        copy_or_move(op);
    for (guint i = 0; op->kind == OP_WIPE && i < op->originals->len && !stopped(op); i++)
        wipe_original(op, op->originals->pdata[i]);
    for (int i = 0; op->paths && op->kind > OP_MOVE && op->from && op->paths[i] &&
                    !stopped(op); i++) {
        const char *p = op->paths[i];
        struct stat st;
        int r = side_stat(op->from, p, &st);
        if (r)
            failed(op, p, r);
        else if (op->kind == OP_DELETE)
            remove_tree(op, p, st.st_mode, true);
        else
            check_tree(op, p, &st);
    }
    /* Whoever cancels it from now on comes too late. What was to be moved, however, may still
     * be in both places. */
    op->cut_short = stopped(op) && (op->kind == OP_MOVE ||
                                    op->progress.items_done < op->progress.items_total);
    if (op->kind <= OP_MOVE) {
        int r = op->to ? vault_sync(op->to) : drive_finish(op->drive);
        if (r)
            failed(op, op->to ? "The vault could not be written completely"
                              : "The files could not be written completely", r);
    }
    wipe(op->buf, CHUNK);
    g_free(op->buf);
    if (op->cb.finished)
        op->cb.finished(op, op->cb.data);
    return NULL;
}

static void other_total(gpointer data, guint64 bytes)
{
    Op *op = data;
    g_mutex_lock(&op->lock);
    op->progress.counting = false;
    op->progress.bytes_total += bytes;
    g_mutex_unlock(&op->lock);
}

static bool other_advance(gpointer data, guint64 bytes)
{
    advance(data, 0, bytes);
    return !stopped(data);
}

static gpointer run_other(gpointer data)
{
    Op *op = data;
    const Progress p = {other_total, other_advance, op};
    op->work(&p, op->work_data);
    op->cut_short = stopped(op);
    if (op->cb.finished)
        op->cb.finished(op, op->cb.data);
    return NULL;
}

static Op *op_new(OpKind kind, const OpCallbacks *cb)
{
    Op *op = g_new0(Op, 1);
    op->kind = kind;
    op->cb = *cb;
    op->errors = g_ptr_array_new_with_free_func(g_free);
    op->originals = g_ptr_array_new_with_free_func(original_free);
    op->progress.counting = true;
    g_mutex_init(&op->lock);
    return op;
}

Op *op_run(void (*work)(const Progress *p, gpointer data), gpointer data,
           const char *target, const OpCallbacks *cb)
{
    Op *op = op_new(OP_OTHER, cb);
    op->drive = drive_open(target);
    op->work = work;
    op->work_data = data;
    op->thread = g_thread_new("work", run_other, op);
    return op;
}

Op *op_start(OpKind kind, Vault *from, char *const *paths, Vault *to,
             const char *dest_dir, char *const *avoid, const OpCallbacks *cb)
{
    Op *op = op_new(kind, cb);
    /* The vaults that take part, and those that are named. */
    const char *own[] = {from ? vault_dir(from) : NULL, to ? vault_dir(to) : NULL};
    guint n = avoid ? g_strv_length((char **)avoid) : 0;
    op->avoid = g_new0(Place, n + 2);
    for (guint i = 0; i < n + 2; i++) {
        const char *p = i < 2 ? own[i] : avoid[i - 2];
        struct stat st;
        if (p && !stat(p, &st))
            op->avoid[op->n_avoid++] = (Place){st.st_dev, st.st_ino};
    }
    op->from = from ? vault_ref(from) : NULL;
    op->to = to ? vault_ref(to) : NULL;
    op->paths = g_strdupv((char **)paths);
    op->dest = g_strdup(dest_dir);
    if (kind == OP_COPY || (kind == OP_MOVE && from != to))
        op->drive = drive_open(to ? vault_dir(to) : dest_dir);
    op->thread = g_thread_new("files", run, op);
    return op;
}

GPtrArray *op_take_originals(Op *op)
{
    return op->kind == OP_COPY && op->originals && op->originals->len
               ? g_steal_pointer(&op->originals) : NULL;
}

Op *op_start_wipe(GPtrArray *originals, const OpCallbacks *cb)
{
    Op *op = op_new(OP_WIPE, cb);
    g_ptr_array_unref(op->originals);
    op->originals = originals;
    op->thread = g_thread_new("files", run, op);
    return op;
}

char **op_wiped(const Op *op)
{
    GPtrArray *a = g_ptr_array_new();
    for (guint i = 0; op->kind == OP_WIPE && i < op->originals->len; i++) {
        const Original *o = op->originals->pdata[i];
        if (o->gone)
            g_ptr_array_add(a, g_strdup(o->path));
    }
    g_ptr_array_add(a, NULL);
    return (char **)g_ptr_array_free(a, FALSE);
}

void op_cancel(Op *op)
{
    g_atomic_int_set(&op->cancelled, 1);
}

void op_progress(Op *op, OpProgress *out)
{
    g_mutex_lock(&op->lock);
    *out = op->progress;
    out->current = g_strdup(op->progress.current);
    g_mutex_unlock(&op->lock);
}

OpKind      op_kind(const Op *op) { return op->kind; }
bool        op_cancelled(const Op *op) { return op->cut_short; }
GPtrArray  *op_errors(const Op *op) { return op->errors; }
guint       op_items_done(const Op *op) { return op->progress.items_done; }
const char *op_first_result(const Op *op) { return op->first_result; }

void op_free(Op *op)
{
    if (!op)
        return;
    g_thread_join(op->thread);
    if (op->from)
        vault_unref(op->from);
    if (op->to)
        vault_unref(op->to);
    g_strfreev(op->paths);
    g_free(op->dest);
    g_free(op->first_result);
    g_ptr_array_unref(op->errors);
    if (op->originals)
        g_ptr_array_unref(op->originals);
    drive_close(op->drive);
    g_free(op->avoid);
    g_free(op->progress.current);
    g_mutex_clear(&op->lock);
    g_free(op);
}
