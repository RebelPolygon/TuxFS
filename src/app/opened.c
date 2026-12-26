/* TuxFS - single files that other programs work with.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Such a file gets a folder of its own, a mount that shows nothing else of the vault. So it
 * opens at once however large it is, there is never a decrypted copy, and it does not matter
 * whether the whole vault is mounted as well, or stops being so. The folder goes away when
 * the programs that had the file open have ended, and with the vault being locked at the
 * latest. */
#include <string.h>

#include "app.h"
#include "files.h"
#include "front.h"

#define LOOK_SECONDS   3
#define GRACE          5            /* looks: one program may still pass it on to another */
#define UNUSED_SECONDS 600          /* nobody has opened it at all */

typedef struct {
    Mount  *mount;                  /* NULL once it has ended */
    char   *path, *folder;
    gint64  since;
    gint64  asked;                  /* the user has chosen "Open with" for it, the last time */
    int     idle;                   /* how many looks ago the last program had ended */
} Opened;

static void opened_free(Opened *o)
{
    g_free(o->path);
    g_free(o->folder);
    g_free(o);
}

static gint64 seconds_now(void)
{
    return g_get_real_time() / G_USEC_PER_SEC;
}

/* ---- ending them ----------------------------------------------------------------------- */

/* Not while tv->opening says that some are on their way. */
GPtrArray *opened_take(TfVault *tv)
{
    GPtrArray *all = tv->opened;
    tv->opened = g_ptr_array_new();
    return all;
}

bool opened_end(GPtrArray *all, bool force, GError **error)
{
    bool ok = true;
    for (guint i = 0; i < all->len; i++) {
        Opened *o = all->pdata[i];
        g_autoptr(GError) e = NULL;
        if (!o->mount || mount_free(o->mount, force, &e))
            o->mount = NULL;
        else if (ok) {
            g_propagate_error(error, g_steal_pointer(&e));
            ok = false;
        }
    }
    return ok;
}

void opened_return(TfVault *tv, GPtrArray *all, bool now)
{
    for (guint i = 0; i < all->len; i++) {
        Opened *o = all->pdata[i];
        if (o->mount) {
            g_ptr_array_add(tv->opened, o);
            continue;
        }
        traces_remove(o->folder, o->since, now);
        opened_free(o);
    }
    g_ptr_array_unref(all);
}

typedef struct {
    TfVault   *tv;
    GPtrArray *all;
    bool       force, asked;        /* by the user */
    GError    *error;
} Ending;

static void end_start(TfVault *tv, GPtrArray *all, bool force, bool asked);

static bool program_ends;

static void end_run(gpointer data)
{
    Ending *e = data;
    opened_end(e->all, e->force, &e->error);
}

static void force_answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (response == 1)
        end_start(tv, opened_take(tv), true, true);
}

static void end_done(gpointer data)
{
    Ending *e = data;
    opened_return(e->tv, e->all, program_ends);
    e->tv->opening--;
    tf_vault_changed(e->tv);
    if (e->asked && g_error_matches(e->error, G_IO_ERROR, G_IO_ERROR_BUSY)) {
        g_autofree char *users = vault_users(e->tv), *names = opened_names(e->tv);
        g_autofree char *title = g_strdup_printf("%s is in use", names);
        g_autofree char *body = g_strdup_printf(
            "%s %s it open. Close it there first. Going on anyway takes it away from there, "
            "and unsaved work may be lost.", *users ? users : "Another program",
            has_or_have(users));
        Question q = {.title = title, .body = body, .labels = {"Cancel", "Take it away"},
                      .destructive = true, .about = e->tv->vault};
        front_ask(&q, force_answered, g_object_ref(e->tv));
    } else if (e->asked && e->error) {
        vault_tell_error(e->tv, e->error);
    }
    g_clear_error(&e->error);
    g_object_unref(e->tv);
    g_free(e);
}

static void end_start(TfVault *tv, GPtrArray *all, bool force, bool asked)
{
    Ending *e = g_new0(Ending, 1);
    e->tv = g_object_ref(tv);
    e->all = all;
    e->force = force;
    e->asked = asked;
    tv->opening++;
    run_async(end_run, end_done, e);
}

void opened_finish(TfVault *tv)
{
    program_ends = true;
    while (tv->opening)
        g_main_context_iteration(NULL, TRUE);
}

void opened_end_all(TfVault *tv)
{
    end_start(tv, opened_take(tv), false, true);
}

/* ---- looking after them ------------------------------------------------------------------ */

static bool is_over(Opened *o)
{
    if (mount_is_gone(o->mount))    /* ejected in a file manager */
        return true;
    const MountUse use = mount_use(o->mount);
    o->idle = use == MOUNT_DONE ? o->idle + 1 : 0;
    return o->idle > GRACE ||
           (use == MOUNT_UNUSED &&
            seconds_now() - o->asked > UNUSED_SECONDS);
}

static gboolean look_after(gpointer timer)
{
    bool any = false;
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        GPtrArray *over = g_ptr_array_new();
        for (guint k = tv->opened->len; k-- > 0;)
            if (is_over(tv->opened->pdata[k]))
                g_ptr_array_add(over, g_ptr_array_steal_index(tv->opened, k));
        any = any || tv->opened->len || over->len;
        if (over->len)
            end_start(tv, over, false, false);
        else
            g_ptr_array_unref(over);
    }
    if (any)
        return G_SOURCE_CONTINUE;
    *(guint *)timer = 0;
    return G_SOURCE_REMOVE;
}

static void start_looking(void)
{
    static guint timer;
    if (!timer)
        timer = g_timeout_add_seconds(LOOK_SECONDS, look_after, &timer);
}

/* ---- opening one --------------------------------------------------------------------------- */

typedef struct {
    TfVault *tv;
    Vault   *vault;
    char    *path, *base, *name;
    bool     film;
    Mount   *mount;
    GError  *error;
} Opening;

/* A film's subtitles come along: players look for them next to it, as "film.srt" or
 * "film.en.srt". */
static bool is_subtitle(const char *name, const char *film)
{
    static const char *const endings[] = {"srt", "ass", "ssa", "vtt", "sub", "idx", "smi",
                                          "sup"};
    const char *dot = strrchr(film, '.'), *last = strrchr(name, '.');
    const size_t stem = dot ? (size_t)(dot - film) : strlen(film);
    if (!last || strncmp(name, film, stem) || name[stem] != '.')
        return false;
    for (guint i = 0; i < G_N_ELEMENTS(endings); i++)
        if (!g_ascii_strcasecmp(last + 1, endings[i]))
            return true;
    return false;
}

static char **what_to_show(const Opening *o, const char *dir)
{
    const char *file = vault_path_name(o->path);
    GPtrArray *names = g_ptr_array_new(), *there = NULL;
    g_ptr_array_add(names, g_strdup(file));
    if (o->film && !vault_list(o->vault, dir, false, &there))
        for (guint i = 0; i < there->len; i++) {
            const VaultEntry *e = there->pdata[i];
            if (S_ISREG(e->st.st_mode) && is_subtitle(e->name, file))
                g_ptr_array_add(names, g_strdup(e->name));
        }
    if (there)
        g_ptr_array_unref(there);
    g_ptr_array_add(names, NULL);
    return (char **)g_ptr_array_free(names, FALSE);
}

static void lost(Mount *m, gpointer data)
{
    /* look_after() will see it. */
}

static void open_run(gpointer data)
{
    static GMutex one_at_a_time;    /* or two would choose the same folder */
    Opening *o = data;
    /* Everybody on this computer can see what is mounted where, so the file is not named. */
    g_autofree char *dir = vault_path_parent(o->path);
    g_autofree char *wanted = g_strconcat(o->name, " (opened)", NULL);
    g_autofree char *label = g_strconcat("TuxFS-", o->name, NULL);
    g_auto(GStrv) names = what_to_show(o, dir);
    g_mutex_lock(&one_at_a_time);
    g_autofree char *folder = mount_place(o->base, wanted);
    o->mount = mount_files(o->vault, dir, names, folder, label, lost, NULL, &o->error);
    g_mutex_unlock(&one_at_a_time);
}

static void launch(Opened *o, Vault *v)
{
    o->asked = seconds_now();
    o->idle = 0;
    g_autofree char *file = g_build_filename(o->folder, vault_path_name(o->path), NULL);
    front_launch(file, LAUNCH_CHOOSE, !vault_read_only(v));
}

static void open_done(gpointer data)
{
    Opening *o = data;
    if (o->mount) {
        Opened *new = g_new0(Opened, 1);
        new->mount = o->mount;
        new->path = g_strdup(o->path);
        new->folder = g_strdup(mount_folder(o->mount));
        new->since = mount_since(o->mount);
        if (o->tv->closing) {       /* too late: locking waits for this */
            GPtrArray *one = g_ptr_array_new();
            g_ptr_array_add(one, new);
            end_start(o->tv, one, true, false);
        } else {
            g_ptr_array_add(o->tv->opened, new);
            launch(new, o->vault);
            start_looking();
            tf_vault_changed(o->tv);
        }
    } else {
        vault_tell_error(o->tv, o->error);
    }
    o->tv->opening--;
    g_clear_error(&o->error);
    vault_unref(o->vault);
    g_object_unref(o->tv);
    g_free(o->path);
    g_free(o->base);
    g_free(o->name);
    g_free(o);
}

void opened_add(TfVault *tv, const char *path)
{
    for (guint i = 0; i < tv->opened->len; i++) {
        Opened *known = tv->opened->pdata[i];
        if (g_str_equal(known->path, path) && !mount_is_gone(known->mount)) {
            launch(known, tv->vault);
            return;
        }
    }
    Opening *o = g_new0(Opening, 1);
    o->tv = g_object_ref(tv);
    o->vault = vault_ref(tv->vault);
    o->path = g_strdup(path);
    o->base = mount_base();
    o->name = g_strdup(tv->name);
    o->film = file_kind(vault_path_name(path), S_IFREG) == FILE_VIDEO;
    tv->opening++;
    run_async(open_run, open_done, o);
}

/* ---- what there is ------------------------------------------------------------------------- */

char *opened_names(TfVault *tv)
{
    if (tv->opened->len != 1)
        return g_strdup_printf("%u files", tv->opened->len);
    const Opened *o = tv->opened->pdata[0];
    g_autofree char *name = display_name(vault_path_name(o->path));
    return g_strdup_printf("“%s”", name);
}

void opened_each(TfVault *tv, void (*func)(Mount *m, gpointer data), gpointer data)
{
    for (guint i = 0; i < tv->opened->len; i++)
        func(((Opened *)tv->opened->pdata[i])->mount, data);
}
