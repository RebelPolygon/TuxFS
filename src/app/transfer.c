/* TuxFS - files on their way: into a vault, out of it, or from one to another.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "files.h"
#include "front.h"

/* "Copying “film.mkv”", or how many it is. */
static char *doing(const char *verb, char *const *paths, guint n)
{
    char items[32];
    g_autofree char *name = n == 1 ? display_name(vault_path_name(paths[0])) : NULL;
    return name && *name ? g_strdup_printf("%s “%s”", verb, name)
                         : g_strdup_printf("%s %s", verb, format_items(n, items));
}

/* ---- cut, copied and dragged files --------------------------------------------------- */

Parcel *parcel_new(TfVault *tv, char *const *paths, bool cut)
{
    Parcel *p = g_new0(Parcel, 1);
    p->refs = 1;
    p->tv = g_object_ref(tv);
    p->vault = vault_ref(tv->vault);
    p->paths = g_strdupv((char **)paths);
    p->cut = cut;
    return p;
}

Parcel *parcel_ref(Parcel *p)
{
    g_atomic_int_inc(&p->refs);
    return p;
}

void parcel_unref(Parcel *p)
{
    if (!g_atomic_int_dec_and_test(&p->refs))
        return;
    g_object_unref(p->tv);
    vault_unref(p->vault);
    g_strfreev(p->paths);
    g_free(p);
}

bool parcel_has(const Parcel *p, const char *path)
{
    return g_strv_contains((const char *const *)p->paths, path);
}

char **parcel_outside(const Parcel *p)
{
    guint n = g_strv_length(p->paths);
    if (!p->tv->mount || p->tv->vault != p->vault)
        return NULL;
    char **out = g_new0(char *, n + 1);
    for (guint i = 0; i < n; i++)
        out[i] = g_strconcat(mount_folder(p->tv->mount), p->paths[i], NULL);
    return out;
}

bool parcel_fits(const Parcel *p, TfVault *to, const char *dest, bool *move)
{
    *move = *move && p->tv == to;
    for (int i = 0; p->tv == to && p->paths[i]; i++) {
        g_autofree char *parent = vault_path_parent(p->paths[i]);
        if (vault_path_within(dest, p->paths[i]) || (*move && g_str_equal(parent, dest)))
            return false;
    }
    return !vault_read_only(to->vault);
}

bool parcel_deliver(const Parcel *p, TfVault *to, const char *dest, bool move, bool pasted)
{
    g_autoptr(GPtrArray) paths = g_ptr_array_new();
    if (!p->tv->vault || p->tv->vault != p->vault) {
        toast("The vault these files come from was locked");
        return false;
    }
    move = move && !vault_read_only(p->vault);
    for (int i = 0; p->paths[i]; i++) {
        g_autofree char *parent = vault_path_parent(p->paths[i]);
        if (p->tv == to && vault_path_within(dest, p->paths[i])) {
            toast("A folder cannot be put into itself");
            return false;
        }
        /* Found by a search, files can come from several folders: also from here. */
        if (!move || p->tv != to || !g_str_equal(parent, dest))
            g_ptr_array_add(paths, p->paths[i]);
    }
    if (!paths->len) {
        if (pasted)
            toast("Already in this folder");
        return false;
    }
    g_autofree char *what = doing(move ? "Moving" : "Copying", (char **)paths->pdata,
                                  paths->len);
    g_ptr_array_add(paths, NULL);
    activity_start(move ? OP_MOVE : OP_COPY, p->tv, (char **)paths->pdata, to, dest, what);
    return true;
}

static Parcel *clip;

Parcel *clip_get(void)
{
    return clip;
}

void clip_set(Parcel *p)
{
    if (p == clip)
        return;
    if (clip)
        parcel_unref(clip);
    clip = p ? parcel_ref(p) : NULL;
    folders_mark_cut();
}

/* ---- from and to the computer ---------------------------------------------------------- */

static void import(TfVault *to, GSList *files, const char *dest)
{
    g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
    /* What lies in a mounted vault is copied from vault to vault: TfVault* -> paths */
    g_autoptr(GHashTable) inside = g_hash_table_new_full(
        NULL, NULL, NULL, (GDestroyNotify)g_ptr_array_unref);
    bool remote = false;
    for (GSList *l = files; l; l = l->next) {
        char *p = g_file_get_path(l->data), *inner = NULL;
        TfVault *tv = p ? vaults_mounted_at(p, &inner) : NULL;
        if (tv && !g_str_equal(inner, "/")) {
            GPtrArray *a = g_hash_table_lookup(inside, tv);
            if (!a)
                g_hash_table_insert(inside, tv,
                                    a = g_ptr_array_new_with_free_func(g_free));
            g_ptr_array_add(a, inner);
            g_free(p);
        } else if (p) {
            g_ptr_array_add(paths, p);
            g_free(inner);
        } else {
            remote = true;
        }
    }
    GHashTableIter it;
    gpointer from, list;
    for (g_hash_table_iter_init(&it, inside); g_hash_table_iter_next(&it, &from, &list);) {
        g_autofree char *copying = doing("Copying", (char **)((GPtrArray *)list)->pdata,
                                         ((GPtrArray *)list)->len);
        g_ptr_array_add(list, NULL);
        activity_start(OP_COPY, from, (char **)((GPtrArray *)list)->pdata, to, dest, copying);
    }
    if (remote)
        toast("Only files on this computer can be imported");
    if (!paths->len)
        return;
    g_autofree char *what = doing("Importing", (char **)paths->pdata, paths->len);
    g_ptr_array_add(paths, NULL);
    activity_start(OP_COPY, NULL, (char **)paths->pdata, to, dest, what);
}

/* A vault that is dropped among files. */
typedef struct {
    TfVault *to;
    Vault   *vault;
    GSList  *files;
    char    *dest;
} Nested;

static void nested_answered(int response, unsigned checked, gpointer data)
{
    Nested *n = data;
    if (response == 2)
        vaults_add_files(n->files);
    else if (response == 1 && n->to->vault == n->vault)
        import(n->to, n->files, n->dest);
    g_object_unref(n->to);
    vault_unref(n->vault);
    g_slist_free_full(n->files, g_object_unref);
    g_free(n->dest);
    g_free(n);
}

static void ask_nested(TfVault *to, GSList *vaults, const char *dest)
{
    const guint count = g_slist_length(vaults);
    g_autofree char *path = g_file_get_path(vaults->data), *base = g_path_get_basename(path);
    g_autofree char *name = display_name(base);
    /* The name also gets on a button. */
    g_autofree char *start = g_utf8_strlen(to->name, -1) > 24
                                 ? g_utf8_substring(to->name, 0, 22) : NULL;
    g_autofree char *into = g_strdup_printf("“%s%s”", start ? start : to->name,
                                            start ? "…" : "");
    g_autofree char *title = count == 1 ? g_strdup_printf("“%s” is a vault", name)
                                        : g_strdup_printf("%u of these are vaults", count);
    g_autofree char *body = g_strdup_printf(
        count == 1 ? "Do you want to open it, or put it into %s like any other %s?"
                   : "Do you want to open them, or put them into %s like any other files?%s",
        into, count > 1 ? "" : g_file_test(path, G_FILE_TEST_IS_DIR) ? "folder" : "file");
    g_autofree char *put = g_strdup_printf("Put into %s", into);
    Nested *n = g_new0(Nested, 1);
    n->to = g_object_ref(to);
    n->vault = vault_ref(to->vault);
    n->files = vaults;
    n->dest = g_strdup(dest);
    const Question q = {
        .title = title,
        .body = body,
        .labels = {"Cancel", put, count == 1 ? "Open as a vault" : "Open as vaults"},
        .about = to->vault,
    };
    front_ask(&q, nested_answered, n);
}

/* A file goes by its name here: looking into all of them could take long, and the window
 * would stand still. */
static bool is_vault(const char *path)
{
    return g_str_has_suffix(path, PACK_SUFFIX) ? g_file_test(path, G_FILE_TEST_IS_REGULAR)
                                               : vault_detect(path) != VAULT_UNKNOWN;
}

/* Vaults that were dropped here were rather meant for the list of vaults. */
void files_import(TfVault *to, GSList *files, const char *dest)
{
    GSList *vaults = NULL, *others = NULL;
    for (GSList *l = files; l; l = l->next) {
        g_autofree char *path = g_file_get_path(l->data), *inner = NULL;
        /* What lies in an open vault already is there on purpose. */
        const bool ask = path && is_vault(path) && !vaults_mounted_at(path, &inner);
        GSList **where = ask ? &vaults : &others;
        *where = g_slist_prepend(*where, ask ? g_object_ref(l->data) : l->data);
    }
    others = g_slist_reverse(others);
    if (others)
        import(to, others, dest);
    g_slist_free(others);
    if (vaults)
        ask_nested(to, g_slist_reverse(vaults), dest);
}

void files_dropped_outside(TfVault *tv, GSList *files)
{
    if (vaults_add_files(files))
        return;
    if (tv)
        toast("“%s” is locked. Unlock it, then drop the files again.", tv->name);
    else
        tell("There is no vault among these",
             "To put files into a vault, open it first, then drop them on it.");
}

/* NULL-terminated */
char **files_paths(const GPtrArray *files)
{
    char **paths = g_new0(char *, files->len + 1);
    for (guint i = 0; i < files->len; i++)
        paths[i] = g_strdup(((TfFile *)files->pdata[i])->path);
    return paths;
}

/* What a question is about. As a parcel, it knows whether the vault is still open. */
static Parcel *chosen(TfVault *tv, const GPtrArray *files)
{
    g_auto(GStrv) paths = files_paths(files);
    return parcel_new(tv, paths, false);
}

static bool still_there(const Parcel *p)
{
    return p->tv->vault && p->tv->vault == p->vault;
}

static void export_to(const char *path, gpointer data)
{
    Parcel *p = data;
    if (path && still_there(p)) {
        g_autofree char *what = doing("Exporting", p->paths, g_strv_length(p->paths));
        activity_start(OP_COPY, p->tv, p->paths, NULL, path, what);
    } else if (path) {
        toast("The vault these files come from was locked");
    }
    parcel_unref(p);
}

void files_export(TfVault *tv, const GPtrArray *files)
{
    if (files->len && settings.allow_export)
        front_choose_folder("Export decrypted copies to…", "Export here", export_to,
                            chosen(tv, files));
}

static void delete_answered(int response, unsigned checked, gpointer data)
{
    Parcel *p = data;
    if (response == 1 && still_there(p)) {
        g_autofree char *what = doing("Deleting", p->paths, g_strv_length(p->paths));
        activity_start(OP_DELETE, p->tv, p->paths, NULL, NULL, what);
    }
    parcel_unref(p);
}

void files_delete(TfVault *tv, const GPtrArray *files)
{
    if (!files->len || vault_read_only(tv->vault))
        return;
    const TfFile *first = files->pdata[0];
    g_autofree char *title =
        files->len == 1 ? g_strdup_printf("Delete “%s”?", first->shown)
                        : g_strdup_printf("Delete %u items?", files->len);
    Question q = {
        .title = title,
        .body = files->len == 1 && first->kind != FILE_FOLDER
                    ? "There is no trash can in a vault. This cannot be undone."
                : files->len == 1
                    ? "Everything in it is deleted as well. There is no trash can in a "
                      "vault, so this cannot be undone."
                    : "Folders are deleted with everything in them. There is no trash "
                      "can in a vault, so this cannot be undone.",
        .labels = {"Cancel", "Delete"},
        .destructive = true,
        .about = tv->vault};
    front_ask(&q, delete_answered, chosen(tv, files));
}
