/* TuxFS - the saved vaults and their state.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#include "core/crypto.h"
#include "files.h"
#include "front.h"

G_DEFINE_FINAL_TYPE(TfVault, tf_vault, G_TYPE_OBJECT)

static guint sig_changed;
static GListStore *store;

static void tf_vault_finalize(GObject *o)
{
    TfVault *tv = TF_VAULT(o);
    g_free(tv->id);
    g_free(tv->path);
    g_free(tv->name);
    g_free(tv->mount_point);
    g_ptr_array_unref(tv->opened);  /* empty, or it could not be locked */
    if (tv->claim >= 0)
        close(tv->claim);
    G_OBJECT_CLASS(tf_vault_parent_class)->finalize(o);
}

static void tf_vault_class_init(TfVaultClass *c)
{
    G_OBJECT_CLASS(c)->finalize = tf_vault_finalize;
    sig_changed = g_signal_new("changed", TF_TYPE_VAULT, G_SIGNAL_RUN_LAST, 0,
                               NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void tf_vault_init(TfVault *tv)
{
    tv->claim = -1;
    tv->opened = g_ptr_array_new();
}

void tf_vault_changed(TfVault *tv)
{
    g_signal_emit(tv, sig_changed, 0);
    tray_refresh();
}

/* ---- the list ------------------------------------------------------------------ */

GListModel *vaults(void)
{
    if (!store)
        store = g_list_store_new(TF_TYPE_VAULT);
    return G_LIST_MODEL(store);
}

/* A portable copy also remembers how to get to a vault from its own folder: a
 * stick with both on it has another path on every computer. */
static char *path_from_home(const char *path)
{
    g_autofree char *home = realpath(portable_home(), NULL);
    size_t same = 0;
    if (!home || *path != '/')
        return NULL;
    for (size_t i = 0; home[i] == path[i] || !home[i]; i++) {
        if (!home[i] ? path[i] == '/' || !path[i] : home[i] == '/')
            same = i;               /* so far, whole names are the same */
        if (!home[i] || !path[i])
            break;
    }
    g_autoptr(GString) s = g_string_new(NULL);
    for (const char *p = home + same; *p; p++)
        if (*p == '/')
            g_string_append(s, "../");
    g_string_append(s, path[same] ? path + same + 1 : ".");
    return g_uri_escape_string(s->str, "/", FALSE);
}

static char *path_near_home(const char *escaped)
{
    g_autofree char *near = g_uri_unescape_string(escaped, NULL);
    char *path = near ? g_canonicalize_filename(near, portable_home()) : NULL;
    if (path && !g_file_test(path, G_FILE_TEST_EXISTS))
        g_clear_pointer(&path, g_free);
    return path;
}

/* ---- the file with the list --------------------------------------------------------- */

/* Another TuxFS may change it as well. These are its contents as they were when it was last
 * read or written here, and which vaults the list had then: what is different now was
 * changed here, or there. */
static GKeyFile *known;
static char **known_order;

static void vault_write(const TfVault *tv, GKeyFile *kf)
{
    g_autofree char *uri = g_filename_to_uri(tv->path, NULL, NULL);
    g_autofree char *near = portable_home() ? path_from_home(tv->path) : NULL;
    g_key_file_set_string(kf, tv->id, "path", uri ? uri : "");
    if (near)
        g_key_file_set_string(kf, tv->id, "near", near);
    g_key_file_set_string(kf, tv->id, "type", tv->type == VAULT_CRYFS ? "cryfs" : "gocryptfs");
    g_key_file_set_string(kf, tv->id, "name", tv->name);
    g_key_file_set_boolean(kf, tv->id, "saved_key", tv->has_saved_key);
    g_key_file_set_boolean(kf, tv->id, "open_at_start", tv->open_at_start);
    g_key_file_set_boolean(kf, tv->id, "read_only", tv->read_only);
    g_key_file_set_boolean(kf, tv->id, "mount", tv->mount_on_unlock);
    g_key_file_set_boolean(kf, tv->id, "packed", tv->packed);
    g_key_file_set_integer(kf, tv->id, "repair", tv->repair);
    if (tv->mount_point)
        g_key_file_set_string(kf, tv->id, "mount_point", tv->mount_point);
}

/* All but its path, which never changes. */
static void vault_read(TfVault *tv, GKeyFile *kf)
{
#define GET(key) g_key_file_get_boolean(kf, tv->id, key, NULL)
    tv->has_saved_key = GET("saved_key");
    tv->open_at_start = GET("open_at_start");
    tv->read_only = GET("read_only");
    tv->mount_on_unlock = GET("mount");
    tv->packed = GET("packed");
#undef GET
    tv->repair = CLAMP(g_key_file_get_integer(kf, tv->id, "repair", NULL), 0, 100);
    g_free(tv->mount_point);
    tv->mount_point = g_key_file_get_string(kf, tv->id, "mount_point", NULL);
    g_free(tv->name);
    tv->name = g_key_file_get_string(kf, tv->id, "name", NULL);
    if (!tv->name) {
        g_autofree char *base = g_path_get_basename(tv->path);
        tv->name = display_name(base);
    }
}

static TfVault *vault_from(GKeyFile *kf, const char *id)
{
    g_autofree char *uri = g_key_file_get_string(kf, id, "path", NULL);
    g_autofree char *type = g_key_file_get_string(kf, id, "type", NULL);
    g_autofree char *near = g_key_file_get_string(kf, id, "near", NULL);
    char *path = near && portable_home() ? path_near_home(near) : NULL;
    if (!path && uri)
        path = g_filename_from_uri(uri, NULL, NULL);
    if (!path)
        return NULL;
    TfVault *tv = g_object_new(TF_TYPE_VAULT, NULL);
    tv->id = g_strdup(id);
    tv->path = path;
    tv->type = !g_strcmp0(type, "cryfs") ? VAULT_CRYFS : VAULT_GOCRYPTFS;
    vault_read(tv, kf);
    return tv;
}

/* NULL if it cannot be read. That does not mean that there are no vaults any more. */
static GKeyFile *list_read(void)
{
    g_autofree char *path = config_path("vaults.ini"), *text = NULL;
    g_autoptr(GKeyFile) kf = g_key_file_new();
    gsize len;
    if (!g_file_get_contents(path, &text, &len, NULL) ||
        (len && !g_key_file_load_from_data(kf, text, len, G_KEY_FILE_KEEP_COMMENTS, NULL)))
        return NULL;
    return g_steal_pointer(&kf);
}

static char **ids_here(void)
{
    const guint n = g_list_model_get_n_items(vaults());
    char **ids = g_new0(char *, n + 1);
    for (guint i = 0; i < n; i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        ids[i] = g_strdup(tv->id);
    }
    return ids;
}

static TfVault *vault_by_id(const char *id)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (g_str_equal(tv->id, id))
            return tv;              /* the list keeps it alive */
    }
    return NULL;
}

/* Whether two files say the same about a vault. */
static bool says_same(GKeyFile *a, GKeyFile *b, const char *id)
{
    static const char *const keys[] = {"name", "saved_key", "open_at_start", "read_only",
                                       "mount", "packed", "repair", "mount_point"};
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        g_autofree char *x = g_key_file_get_value(a, id, keys[i], NULL);
        g_autofree char *y = g_key_file_get_value(b, id, keys[i], NULL);
        if (g_strcmp0(x, y))
            return false;
    }
    return true;
}

static bool has(char *const *ids, const char *id)
{
    return ids && g_strv_contains((const char *const *)ids, id);
}

/* Whether the vaults that both have are in another order. */
static bool reordered(char *const *a, char *const *b)
{
    char *const *rest = b;
    for (; a && *a; a++) {
        if (!has(b, *a))
            continue;
        while (*rest && !g_str_equal(*rest, *a))
            rest++;
        if (!*rest)
            return true;
        rest++;
    }
    return false;
}

static bool in_use(TfVault *tv)
{
    return tv->vault || tv->busy || activity_running(tv);
}

/* Takes over what the other one has changed. ours: the list as this one would write it. */
static void list_merge(GKeyFile *file, GKeyFile *ours, char *const *theirs)
{
    for (guint i = g_list_model_get_n_items(vaults()); i-- > 0;) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        const bool there = g_key_file_has_group(file, tv->id);
        const bool changed = !g_key_file_has_group(known, tv->id) ||
                             !says_same(ours, known, tv->id);
        if (!there && !changed && !in_use(tv)) {
            g_key_file_remove_group(ours, tv->id, NULL);
            g_list_store_remove(store, i);
        } else if (there && !changed && !says_same(file, known, tv->id)) {
            vault_read(tv, file);
            vault_write(tv, ours);
            tf_vault_changed(tv);
        }
    }
    for (; *theirs; theirs++) {
        if (g_key_file_has_group(known, *theirs) || vault_by_id(*theirs))
            continue;               /* removed here, or there already */
        g_autoptr(TfVault) tv = vault_from(file, *theirs);
        if (tv) {
            vault_write(tv, ours);
            g_list_store_append(store, tv);
        }
    }
}

/* The groups of one file in another order: first, then all that is missing of second. */
static GKeyFile *in_order(GKeyFile *kf, char *const *first, char *const *second)
{
    GKeyFile *to = g_key_file_new();
    for (int round = 0; round < 2; round++)
        for (char *const *id = round ? second : first; *id; id++) {
            if (!g_key_file_has_group(kf, *id) || g_key_file_has_group(to, *id))
                continue;
            g_auto(GStrv) keys = g_key_file_get_keys(kf, *id, NULL, NULL);
            for (int k = 0; keys[k]; k++) {
                g_autofree char *value = g_key_file_get_value(kf, *id, keys[k], NULL);
                g_key_file_set_value(to, *id, keys[k], value);
            }
        }
    return to;
}

static bool list_unsaved, order_unsaved;

static void list_sync(bool write)
{
    const int lock = config_lock();
    g_autoptr(GKeyFile) file = list_read(), ours = g_key_file_new();
    g_autoptr(GError) e = NULL;
    if (!known)
        known = g_key_file_new();
    if (!file)
        file = g_key_file_ref(known);
    g_auto(GStrv) theirs = g_key_file_get_groups(file, NULL);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        vault_write(tv, ours);
    }
    list_merge(file, ours, theirs);
    char **here = ids_here();
    order_unsaved = order_unsaved || reordered(known_order, here);
    if (write) {
        g_autofree char *path = config_path("vaults.ini");
        g_autoptr(GKeyFile) result = in_order(ours, order_unsaved ? here : theirs, here);
        list_unsaved = !g_key_file_save_to_file(result, path, &e);
        if (!list_unsaved) {
            g_key_file_unref(file);
            file = g_key_file_ref(result);
            order_unsaved = false;
        }
    }
    /* Only what is in the file is known: all else counts as changed here, until it is. */
    g_key_file_unref(known);
    known = g_key_file_ref(file);
    config_unlock(lock);
    g_strfreev(known_order);
    known_order = here;
    if (e)
        toast("The list of vaults could not be saved: %s", e->message);
}

void vaults_load(void)
{
    g_auto(GStrv) ids = NULL;
    vaults();
    known = list_read();
    if (!known)
        known = g_key_file_new();
    ids = g_key_file_get_groups(known, NULL);
    for (int i = 0; ids[i]; i++) {
        g_autoptr(TfVault) tv = vault_from(known, ids[i]);
        if (tv)
            g_list_store_append(store, tv);
    }
    known_order = ids_here();
}

void vaults_save(void)
{
    list_sync(true);
}

void vaults_save_now(void)
{
    if (list_unsaved)
        list_sync(true);
}

static void list_changed(void)
{
    list_sync(false);
}

void vaults_watch(void)
{
    config_watch("vaults.ini", list_changed);
}

/* ---- what is in the list -------------------------------------------------------------- */

static void add_folder(Mount *m, gpointer places)
{
    g_ptr_array_add(places, g_strdup(mount_folder(m)));
}

char **vaults_places(bool mounted)
{
    GPtrArray *a = g_ptr_array_new();
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (mounted && !tv->vault)
            continue;
        g_ptr_array_add(a, g_strdup(tv->path));
        g_ptr_array_add(a, g_strconcat(tv->path, ".repair", NULL));
        if (tv->vault)              /* the working copy, for a vault file */
            g_ptr_array_add(a, g_strdup(vault_dir(tv->vault)));
        if (mounted && tv->mount)
            add_folder(tv->mount, a);
        if (mounted)
            opened_each(tv, add_folder, a);
    }
    g_ptr_array_add(a, NULL);
    return (char **)g_ptr_array_free(a, FALSE);
}

typedef struct {
    const char *path;
    char       *inner;
} Within;

static void look_within(Mount *m, gpointer data)
{
    Within *w = data;
    if (!w->inner)
        w->inner = mount_inner(m, w->path);
}

TfVault *vaults_mounted_at(const char *path, char **inner)
{
    g_autofree char *real = realpath(path, NULL);
    for (guint i = 0; real && i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        Within w = {real, NULL};
        if (tv->vault && tv->mount)
            look_within(tv->mount, &w);
        if (tv->vault)
            opened_each(tv, look_within, &w);
        if (w.inner) {
            *inner = w.inner;
            return tv;              /* the list still has it */
        }
    }
    return NULL;
}

bool vault_is_out(TfVault *tv)
{
    return tv->mount || tv->opened->len;
}

static void add_users(Mount *m, gpointer names)
{
    g_auto(GStrv) users = mount_users(m);
    for (int i = 0; users[i]; i++)
        if (!g_ptr_array_find_with_equal_func(names, users[i], g_str_equal, NULL))
            g_ptr_array_add(names, g_strdup(users[i]));
}

char *vault_users(TfVault *tv)
{
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    if (tv->mount)
        add_users(tv->mount, names);
    opened_each(tv, add_users, names);
    g_ptr_array_add(names, NULL);
    return g_strjoinv(", ", (char **)names->pdata);
}

const char *has_or_have(const char *users)
{
    return strstr(users, ", ") ? "still have" : "still has";
}

static void look_at_use(Mount *m, gpointer used)
{
    if (mount_use(m) == MOUNT_IN_USE)
        *(bool *)used = true;
}

bool vault_in_use(TfVault *tv)
{
    bool used = false;
    opened_each(tv, look_at_use, &used);
    g_auto(GStrv) users = !used && tv->mount ? mount_users(tv->mount) : NULL;
    return used || (users && users[0]);
}

TfVault *vaults_find_path(const char *path)
{
    g_autofree char *want = realpath(path, NULL);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        g_autofree char *have = realpath(tv->path, NULL);
        if (g_str_equal(tv->path, path) || (want && !g_strcmp0(have, want)))
            return tv;              /* the list keeps it alive */
    }
    return NULL;
}

char *tf_vault_dir(TfVault *tv)
{
    return tv->packed ? packed_dir(tv->id) : g_strdup(tv->path);
}

TfVault *vaults_add(const char *path, VaultType type, bool packed, const char *name)
{
    TfVault *tv = g_object_new(TF_TYPE_VAULT, NULL);
    tv->id = g_uuid_string_random();
    tv->path = g_strdup(path);
    tv->type = type;
    tv->packed = packed;
    tv->name = g_strdup(name);
    vaults();
    g_list_store_append(store, tv);
    g_object_unref(tv);
    vaults_save();
    return tv;
}

static VaultType type_at(const char *path)
{
    return g_file_test(path, G_FILE_TEST_IS_REGULAR) ? pack_detect(path)
                                                     : vault_detect(path);
}

void vaults_add_path(const char *path)
{
    TfVault *there = vaults_find_path(path);
    if (there) {
        front_select(there);
        toast("“%s” is already in the list", there->name);
        return;
    }
    bool file = g_file_test(path, G_FILE_TEST_IS_REGULAR);
    VaultType type = type_at(path);
    if (type == VAULT_UNKNOWN) {
        g_autofree char *shown = home_relative(path);
        g_autofree char *body = g_strdup_printf(
            file ? "There is no gocryptfs or CryFS vault in %s."
                 : "%s has no gocryptfs.conf or cryfs.config file. Choose the folder that "
                   "contains one of them.", shown);
        tell(file ? "This is not a vault file" : "This folder is not a vault", body);
        return;
    }
    g_autofree char *base = g_path_get_basename(path);
    if (file && g_str_has_suffix(base, PACK_SUFFIX))
        base[strlen(base) - strlen(PACK_SUFFIX)] = 0;
    g_autofree char *name = display_name(base);
    g_autoptr(TfVault) tv = g_object_ref(vaults_add(path, type, file, name));
    if (file)
        tv->repair = pack_repair_percent(path);
    else
        repair_info(path, NULL, &tv->repair, NULL);
    if (tv->repair)
        vaults_save();
    front_select(tv);
    if (access(path, W_OK))
        toast("You may only read this %s, so the vault opens read-only",
              file ? "file" : "folder");
}

bool vaults_add_files(GSList *files)
{
    bool any = false;
    for (GSList *l = files; l; l = l->next) {
        g_autofree char *path = g_file_get_path(l->data);
        if (path && type_at(path) != VAULT_UNKNOWN) {
            vaults_add_path(path);
            any = true;
        }
    }
    return any;
}

bool vaults_mounted(char **names)
{
    g_autoptr(GString) s = g_string_new(NULL);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (vault_is_out(tv))
            g_string_append_printf(s, "%s“%s”", s->len ? ", " : "", tv->name);
    }
    if (names)
        *names = g_strdup(s->str);
    return s->len > 0;
}

static gpointer delete_key(gpointer id)
{
    keyring_delete(id, NULL);
    g_free(id);
    return NULL;
}

void vault_forget_key(TfVault *tv)
{
    g_thread_unref(g_thread_new("keyring", delete_key, g_strdup(tv->id)));
    tv->has_saved_key = false;
    vaults_save();
    tf_vault_changed(tv);
}

void vault_rename_to(TfVault *tv, const char *name)
{
    char *copy = g_strdup(name);
    g_free(tv->name);
    tv->name = copy;
    vaults_save();
    tf_vault_changed(tv);
}

void vaults_remove(TfVault *tv)
{
    guint pos;
    if (tv->has_saved_key)
        g_thread_unref(g_thread_new("keyring", delete_key, g_strdup(tv->id)));
    /* It has no changes, see actions.c. But another TuxFS may work with it. */
    if (tv->packed && vault_claim(tv, NULL)) {
        packed_discard(tv->id);
        vault_release(tv);
    }
    if (g_list_store_find(store, tv, &pos))
        g_list_store_remove(store, pos);
    vaults_save();
}

guint vaults_open_count(void)
{
    guint n = 0;
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        n += tv->vault != NULL;
    }
    return n;
}

/* ---- background jobs -------------------------------------------------------------- */

typedef struct {
    TfVault       *tv;
    /* As they were in the beginning: the thread must not look at tv. */
    char          *id, *path, *name;
    bool           packed;
    int            repair;
    char          *notice;
    Progress       progress;
    guint64        bytes_done, bytes_total;
    Drive         *drive;           /* only while its file is written */
    char          *password;        /* locked memory */
    VaultKey       key;
    bool           save_key, locked, unfinished;
    VaultOpenFlags flags;
    LockFlags      how;
    VaultFunc      func;
    gpointer       data;
    Vault         *vault;
    Mount         *mount;
    GPtrArray     *opened;          /* only while locking */
    char          *folder;
    gint64         mounted_since;   /* 0 unless it was */
    GError        *error, *key_error;
} Job;

/* Progress in units of 64 KiB, so that it fits into what can be set atomically. */
static void job_total(gpointer data, guint64 bytes)
{
    Job *j = data;
    j->bytes_total += bytes;
    g_atomic_int_set(&j->tv->step_total, (gint)(j->bytes_total >> 16));
}

static bool job_advance(gpointer data, guint64 bytes)
{
    Job *j = data;
    j->bytes_done += bytes;
    g_atomic_int_set(&j->tv->step_done, (gint)(j->bytes_done >> 16));
    drive_wrote(j->drive, bytes);
    return true;
}

static Job *job_new(TfVault *tv, VaultFunc func, gpointer data)
{
    Job *j = g_new0(Job, 1);
    j->tv = g_object_ref(tv);
    j->id = g_strdup(tv->id);
    j->path = g_strdup(tv->path);
    j->name = g_strdup(tv->name);
    j->packed = tv->packed;
    j->repair = tv->repair;
    j->progress = (Progress){job_total, job_advance, j};
    j->func = func;
    j->data = data;
    return j;
}

static void job_free(Job *j)
{
    if (j->password)
        secret_free(j->password, strlen(j->password) + 1);
    vault_key_clear(&j->key);
    g_clear_error(&j->error);
    g_clear_error(&j->key_error);
    g_free(j->folder);
    g_free(j->id);
    g_free(j->path);
    g_free(j->name);
    g_free(j->notice);
    g_object_unref(j->tv);
    g_free(j);
}

/* step: shown with progress, or NULL */
static void job_begin(Job *j, const char *step)
{
    j->tv->busy = true;
    j->tv->step = step;
    j->tv->step_done = j->tv->step_total = 0;
    j->bytes_done = j->bytes_total = 0;
    tf_vault_changed(j->tv);
}

static void job_run(Job *j, const char *step, AsyncFunc work, AsyncFunc done)
{
    job_begin(j, step);
    run_async(work, done, j);
}

/* Common end: reports to whoever asked. */
static void job_end(Job *j)
{
    j->tv->busy = false;
    j->tv->step = NULL;
    tf_vault_changed(j->tv);
    if (j->func)
        j->func(j->tv, j->error, j->data);
    if (j->notice)
        tell(j->name, j->notice);
    job_free(j);
}

/* ---- unlocking ------------------------------------------------------------------- */

static void unlock_run(gpointer data)
{
    Job *j = data;
    VaultSecret secret = {.password = j->password};
    VaultKey derived = {0};
    g_autofree char *state = state_path();
    if (!j->password) {
        if (!j->key.data && !keyring_load(j->id, &j->key, &j->error)) {
            if (!j->error)
                g_set_error_literal(&j->error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                                    "The keyring has no key for this vault.");
            return;
        }
        secret.key = j->key.data;
        secret.key_len = j->key.len;
    }
    if (j->packed) {
        g_autofree char *dir = packed_dir(j->id), *place = g_path_get_dirname(j->path);
        /* What cannot be written back must not be changed. */
        if (g_access(j->path, W_OK) || g_access(place, W_OK))
            j->flags |= VAULT_OPEN_READ_ONLY;
        bool damaged;
        if (packed_prepare(j->path, j->id, j->name, &secret, &derived, &j->progress,
                           &damaged, &j->notice, &j->error)) {
            secret = (VaultSecret){.key = derived.data, .key_len = derived.len};
            if (damaged)
                j->flags |= VAULT_OPEN_READ_ONLY;
            j->vault = vault_open(dir, &secret, j->flags, state, NULL, &j->error);
        }
        /* What the file has counts, another computer may have changed it. But if its
         * repair data was cut off, it gets new one. */
        int percent = pack_repair_percent(j->path);
        if (percent || pack_ends_well(j->path))
            j->repair = percent;
    } else {
        j->vault = vault_open(j->path, &secret, j->flags, state,
                              j->save_key ? &derived : NULL, &j->error);
        if (j->vault && !j->repair)
            repair_info(j->path, NULL, &j->repair, NULL);
    }
    if (j->vault && j->save_key)
        keyring_store(j->id, j->name, derived.data, derived.len, &j->key_error);
    vault_key_clear(&derived);
}

static void mount_after_unlock(TfVault *tv, GError *error, gpointer data)
{
    if (error)
        toast("Could not mount: %s", error->message);
}

static void unlock_done(gpointer data)
{
    Job *j = data;
    g_autoptr(TfVault) tv = g_object_ref(j->tv);
    if (j->vault) {
        tv->vault = j->vault;
        tv->since = g_get_monotonic_time();
        tv->wanted = 0;
        if (tv->repair != j->repair) {
            tv->repair = j->repair;
            vaults_save();
        }
        if (j->key_error)
            toast("The key was not saved: %s", j->key_error->message);
        else if (j->save_key) {
            tv->has_saved_key = true;
            vaults_save();
        }
    } else {
        vault_release(tv);
    }
    job_end(j);
    if (tv->vault && tv->mount_on_unlock && settings.allow_mount && !tv->busy)
        tf_vault_mount(tv, mount_after_unlock, NULL);
}

static void unlock_refused(Job *j)
{
    if (j->func)
        j->func(j->tv, j->error, j->data);
    job_free(j);
}

static void unlock(Job *j)
{
    if (j->tv->busy || j->tv->vault) {
        job_free(j);
        return;
    }
    if (!activity_yield(j->tv)) {
        g_set_error_literal(&j->error, G_IO_ERROR, G_IO_ERROR_BUSY,
                            "The files of this vault are being worked on. Unlock it when "
                            "that is done.");
        unlock_refused(j);
        return;
    }
    if (!vault_claim(j->tv, &j->error)) {
        unlock_refused(j);
        return;
    }
    j->save_key = j->save_key && settings.allow_saved_keys;
    if (j->tv->read_only)
        j->flags |= VAULT_OPEN_READ_ONLY;
    job_run(j, j->packed ? "Unpacking" : NULL, unlock_run, unlock_done);
}

void tf_vault_unlock(TfVault *tv, const char *password, bool save_key,
                     VaultOpenFlags flags, VaultFunc func, gpointer data)
{
    Job *j = job_new(tv, func, data);
    if (password) {
        j->password = secret_new(strlen(password) + 1);
        strcpy(j->password, password);
    }
    j->save_key = save_key;
    j->flags = flags;
    unlock(j);
}

void tf_vault_unlock_with_key(TfVault *tv, VaultKey *key, bool save_key,
                              VaultFunc func, gpointer data)
{
    Job *j = job_new(tv, func, data);
    j->key = *key;
    *key = (VaultKey){0};
    j->save_key = save_key;
    /* It was made just now, whatever used to be in that folder. */
    j->flags = VAULT_OPEN_ACCEPT_REPLACED;
    unlock(j);
}

/* ---- locking and mounting ----------------------------------------------------------- */

/* Nobody else can look at the mount from here on, as it may go at any time. Remembers
 * what may have left traces, for when it is gone. */
static void job_takes_mount(Job *j)
{
    j->mount = g_steal_pointer(&j->tv->mount);
    if (j->mount) {
        j->folder = g_strdup(mount_folder(j->mount));
        j->mounted_since = mount_since(j->mount);
    }
}

static bool unmount_job(Job *j)
{
    if (j->opened && !opened_end(j->opened, j->how & LOCK_FORCE, &j->error))
        return false;
    if (j->mount && !mount_free(j->mount, j->how & LOCK_FORCE, &j->error))
        return false;
    j->mount = NULL;
    return true;
}

/* False if changes could not be written and are still in memory. *lost is the error if
 * they could not be written and are gone. */
static bool write_out(Job *j, int *lost)
{
    int r = vault_generation(j->vault) ? vault_sync(j->vault) : 0;
    int kept = vault_unwritten(j->vault);
    if (kept && !(j->how & LOCK_DISCARD)) {
        g_set_error_literal(&j->error, VAULT_ERROR, VAULT_ERROR_UNWRITTEN,
                            g_strerror(-kept));
        return false;
    }
    *lost = *lost ? *lost : r;
    return true;
}

static void lock_run(gpointer data)
{
    Job *j = data;
    int r = 0;
    /* First of all, so that all stays as it is should this fail. And again afterwards,
     * for what other programs wrote in the meantime. */
    if (!write_out(j, &r) || !unmount_job(j) || !write_out(j, &r))
        return;
    int last = vault_lock(j->vault);
    r = r ? r : last;
    j->locked = true;
    /* What was written halfway must not get into the file. */
    j->unfinished = r && vault_type(j->vault) == VAULT_CRYFS;
    if (j->packed && !j->unfinished)
        packed_closed(j->id);
    if (r && j->packed && j->unfinished)
        g_set_error(&j->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "The vault is locked, but the latest changes could not be written: "
                    "%s. Its file is as it was before. Unlock and lock the vault once more "
                    "when that is possible again.", g_strerror(-r));
    else if (r)
        g_set_error(&j->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "The vault is locked, but the latest changes could not be "
                    "written: %s.", g_strerror(-r));
}

static void recovered(TfVault *tv, GError *error, gpointer data)
{
    if (error)
        toast("“%s”: %s", tv->name, error->message);
    else
        toast("“%s”: the last changes are in the file now", tv->name);
}

/* The vault is locked already: this only handles encrypted files. */
static void pack_run(gpointer data)
{
    Job *j = data;
    GError *e = NULL;
    j->drive = drive_open(j->path);
    const bool ok =
        packed_finish(j->path, j->id, j->name, j->repair, &j->progress, &j->notice, &e);
    drive_close(g_steal_pointer(&j->drive));
    if (ok)
        return;
    if (!j->error)
        g_set_error(&j->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    "The vault is locked, but its file could not be written. %s Your "
                    "changes are kept on this computer and go into the file as soon "
                    "as that works.", e->message);
    g_error_free(e);
}

static void pack_done(gpointer data)
{
    g_autoptr(TfVault) tv = g_object_ref(((Job *)data)->tv);
    vault_release(tv);
    job_end(data);
}

static void lock_done(gpointer data)
{
    Job *j = data;
    g_autoptr(TfVault) tv = g_object_ref(j->tv);
    tv->closing = false;
    if (j->locked) {
        front_vault_locked(tv->vault);
        tf_files_forget(tv->vault);
        g_clear_pointer(&tv->vault, vault_unref);
    }
    opened_return(tv, j->opened, false);
    tv->mount = j->mount;
    if (!tv->mount)
        traces_remove(j->folder, j->mounted_since, false);
    if (tv->vault) {
        job_end(j);
    } else if (j->unfinished) {
        vault_release(tv);
        job_end(j);
    } else if (tv->packed) {
        j->repair = tv->repair;
        job_run(j, "Packing", pack_run, pack_done);
    } else {
        vault_release(tv);
        job_end(j);
        repair_after_lock(tv);
    }
}

void vaults_recover(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        /* One that is being unlocked takes care of it by itself, and so does another TuxFS
         * that has it open. */
        if (!tv->packed || tv->busy || tv->vault || !vault_claim(tv, NULL))
            continue;
        const PackedState state = packed_state(tv->id, tv->type);
        if (state == PACKED_WAITING) {
            job_run(job_new(tv, recovered, NULL), "Packing", pack_run, pack_done);
            continue;
        }
        vault_release(tv);
        if (state == PACKED_UNFINISHED)
            toast("“%s” has changes that are not in its file yet. Unlock it once to "
                  "complete them.", tv->name);
    }
}

/* A file may just be on its way to another program, or back. That takes a moment only. */
static gboolean lock_when_free(gpointer data)
{
    Job *j = data;
    if (j->tv->opening)
        return G_SOURCE_CONTINUE;
    j->opened = opened_take(j->tv);
    job_takes_mount(j);
    run_async(lock_run, lock_done, j);
    return G_SOURCE_REMOVE;
}

void tf_vault_lock(TfVault *tv, LockFlags flags, VaultFunc func, gpointer data)
{
    if (!tv->vault || tv->busy)
        return;
    activity_cancel(tv);
    Job *j = job_new(tv, func, data);
    j->how = flags;
    j->vault = tv->vault;
    tv->closing = true;
    job_begin(j, NULL);
    if (lock_when_free(j) == G_SOURCE_CONTINUE)
        g_timeout_add(20, lock_when_free, j);
}

static gboolean mount_lost_idle(gpointer data)
{
    TfVault *tv = data;
    if (tv->busy) {                 /* something else may have to do with it */
        g_timeout_add(100, mount_lost_idle, tv);
        return G_SOURCE_REMOVE;
    }
    if (tv->mount && mount_is_gone(tv->mount)) {
        g_autofree char *folder = g_strdup(mount_folder(tv->mount));
        gint64 since = mount_since(tv->mount);
        mount_free(tv->mount, true, NULL);
        tv->mount = NULL;
        traces_remove(folder, since, false);
        tf_vault_changed(tv);
        toast(background_is_on() ? "“%s” was ejected, so it is locked now"
                                      : "“%s” was ejected. The vault is still open here.",
              tv->name);
    }
    g_object_unref(tv);
    return G_SOURCE_REMOVE;
}

static void mount_lost(Mount *m, gpointer data)
{
    g_idle_add(mount_lost_idle, g_object_ref(data));
}

char *mount_base(void)
{
    return *settings.mount_dir ? g_strdup(settings.mount_dir)
                               : g_build_filename(g_get_home_dir(), "Vaults", NULL);
}

void mounts_recover(void)
{
    g_autofree char *base = mount_base();
    mount_clean_up(base);
    /* Only the folder may be left, too. rmdir() takes away none with something in it, and
     * none where something is mounted. */
    for (guint i = 0; !*settings.mount_dir && i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        g_autofree char *plain = g_strdelimit(g_strdup(tv->name), "/", '-');
        g_autofree char *folder = g_build_filename(base, plain, NULL);
        if (!tv->mount_point || !*tv->mount_point)
            g_rmdir(folder);
    }
    if (!*settings.mount_dir)
        g_rmdir(base);
}

/* An empty mounted vault looks like an empty folder, but is not. */
char *mount_place(const char *base, const char *name)
{
    g_autofree char *plain = g_strdelimit(g_strdup(name), "/", '-');
    for (int n = 1;; n++) {
        char *p = n == 1 ? g_build_filename(base, plain, NULL)
                         : g_strdup_printf("%s/%s %d", base, plain, n);
        GDir *d = g_dir_open(p, 0, NULL);
        const bool usable = (d ? !g_dir_read_name(d) : !g_file_test(p, G_FILE_TEST_EXISTS)) &&
                            !mount_in_way(p);
        if (d)
            g_dir_close(d);
        if (usable || n > 99)
            return p;
        g_free(p);
    }
}

static char *choose_folder(TfVault *tv)
{
    if (tv->mount_point && *tv->mount_point)
        return g_strdup(tv->mount_point);
    g_autofree char *base = mount_base();
    return mount_place(base, tv->name);
}

static void mount_run(gpointer data)
{
    Job *j = data;
    g_autofree char *label = g_strconcat("TuxFS-", j->name, NULL);
    j->mount = mount_new(j->vault, j->folder, label, mount_lost, j->tv, &j->error);
}

static void mount_done(gpointer data)
{
    Job *j = data;
    j->tv->mount = j->mount;
    if (!j->mount)
        traces_remove(j->folder, j->mounted_since, false);
    job_end(j);
}

void tf_vault_mount(TfVault *tv, VaultFunc func, gpointer data)
{
    if (!tv->vault || tv->busy || tv->mount)
        return;
    Job *j = job_new(tv, func, data);
    j->vault = tv->vault;
    j->folder = choose_folder(tv);
    job_run(j, NULL, mount_run, mount_done);
}

static void unmount_run(gpointer data)
{
    unmount_job(data);
}

void tf_vault_unmount(TfVault *tv, bool force, VaultFunc func, gpointer data)
{
    if (!tv->mount || tv->busy)
        return;
    Job *j = job_new(tv, func, data);
    j->how = force ? LOCK_FORCE : 0;
    job_takes_mount(j);
    job_run(j, NULL, unmount_run, mount_done);
}

void vaults_lock_all_now(void)
{
    activity_cancel(NULL);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        /* A job in progress owns the vault; let it finish. */
        vault_stop_waiting(tv);
        tv->closing = true;
        while (tv->busy)
            g_main_context_iteration(NULL, TRUE);
        tv->closing = true;         /* a job may have ended that */
        opened_finish(tv);
        if (tv->mount) {
            g_autofree char *folder = g_strdup(mount_folder(tv->mount));
            gint64 since = mount_since(tv->mount);
            mount_free(tv->mount, true, NULL);
            traces_remove(folder, since, true);
        }
        tv->mount = NULL;
        GPtrArray *opened = opened_take(tv);
        opened_end(opened, true, NULL);
        opened_return(tv, opened, true);
        bool was_open = tv->vault != NULL, unfinished = false;
        if (tv->vault) {
            int r = vault_lock(tv->vault);
            if (r)
                g_printerr("tuxfs: %s: the latest changes could not be "
                           "written: %s\n", tv->name, g_strerror(-r));
            unfinished = r && tv->type == VAULT_CRYFS;
            if (tv->packed && !unfinished)
                packed_closed(tv->id);
            front_vault_locked(tv->vault);
            vault_unref(tv->vault);
        }
        tv->vault = NULL;
        g_autoptr(GError) e = NULL;
        if (was_open && tv->packed && !unfinished)
            packed_finish(tv->path, tv->id, tv->name, tv->repair, NULL, NULL, &e);
        else if (was_open && !tv->packed && tv->repair)
            repair_update(tv->path, tv->repair, NULL, &e);
        if (e)
            g_printerr("tuxfs: %s: %s\n", tv->name, e->message);
    }
    traces_finish();
}
