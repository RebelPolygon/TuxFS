/* TuxFS - the files in one folder, or those that a search found, kept up to date.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

#include "files.h"

#define SEARCH_LIMIT    5000

typedef struct {
    char *dir, *selected;
} Place;

struct Folder {
    int          refs;              /* the owner, and work in the background */
    bool         closed;
    TfVault     *tv;
    Vault       *vault;
    FolderFuncs  funcs;
    gpointer     data;
    GListStore  *store;             /* of TfFile */

    char        *dir;               /* what is shown */
    GPtrArray   *history;           /* of Place */
    guint        at;
    guint        serial;            /* of the listing or search wanted last */
    bool         loading;
    bool         slow;              /* for so long that it should be shown */
    guint        loading_timer, poll_timer;
    guint        generation;        /* of the vault when listed */
    gint64       load_cost, load_end;
    gint64       dir_time;
    char        *unreadable;        /* why, or NULL */
    char        *query;             /* what is searched for, or NULL */
    GCancellable *work;             /* the search, or adding up folder sizes */
    char        *space;
    guint        damage, ticks;
    int          unwritten;
};

static GList *all;                  /* of Folder */

static void sizes_start(Folder *f);
static void space_start(Folder *f);
static void mark_cut(Folder *f);

static Folder *folder_ref(Folder *f)
{
    f->refs++;
    return f;
}

static void folder_unref(Folder *f)
{
    if (--f->refs)
        return;
    g_object_unref(f->store);
    g_clear_object(&f->work);
    g_ptr_array_unref(f->history);
    g_free(f->dir);
    g_free(f->query);
    g_free(f->unreadable);
    g_free(f->space);
    vault_unref(f->vault);
    g_object_unref(f->tv);
    g_free(f);
}

static void place_free(gpointer data)
{
    Place *p = data;
    g_free(p->dir);
    g_free(p->selected);
    g_free(p);
}

static Place *here(Folder *f)
{
    return f->at < f->history->len ? f->history->pdata[f->at] : NULL;
}

static void changed(Folder *f)
{
    if (!f->closed)
        f->funcs.changed(f->data);
}

GListModel *folder_files(Folder *f)
{
    return G_LIST_MODEL(f->store);
}

TfVault *folder_vault(Folder *f)
{
    return f->tv;
}

const char *folder_dir(Folder *f)
{
    return f->dir;
}

const char *folder_query(Folder *f)
{
    return f->query;
}

bool folder_busy(Folder *f)
{
    return f->loading;
}

const char *folder_space(Folder *f)
{
    return f->space ? f->space : "";
}

FolderState folder_state(Folder *f, const char **title, const char **text)
{
    const bool any = g_list_model_get_n_items(G_LIST_MODEL(f->store)) > 0;
    *title = *text = "";
    if (f->slow || (f->loading && !any && (f->query || !f->dir)))
        return FOLDER_LOADING;
    if (f->unreadable) {
        *title = "This folder cannot be read";
        *text = f->unreadable;
        return FOLDER_UNREADABLE;
    }
    if (any)
        return FOLDER_FILES;
    if (f->query) {
        *title = "Nothing found";
        *text = "No name in this folder or below it matches.";
        return FOLDER_NOT_FOUND;
    }
    *title = "This folder is empty";
    if (!vault_read_only(f->vault))
        *text = "Drop files here to encrypt them into the vault.";
    return FOLDER_EMPTY;
}

char *folder_status(Folder *f, const GPtrArray *selected)
{
    const guint n = g_list_model_get_n_items(G_LIST_MODEL(f->store));
    guint64 size = 0;
    bool known = true;
    char items[32];
    for (guint i = 0; i < selected->len; i++) {
        const TfFile *one = selected->pdata[i];
        size += one->size;
        known = known && (one->size_known || one->kind != FILE_FOLDER);
    }
    g_autofree char *amount = format_size(size);
    if (selected->len)
        return g_strdup_printf("%u of %s selected%s%s", selected->len, format_items(n, items),
                               known ? " · " : "", known ? amount : "");
    if (f->query)
        return g_strdup_printf("%u found%s", n, f->loading ? " so far…" : "");
    return g_strdup(format_items(n, items));
}

/* ======================================================================== */
/* Listing                                                                   */
/* ======================================================================== */

typedef struct {
    Folder    *f;
    Vault     *vault;
    char      *dir, *select;
    int        to;                  /* a place in the history, or -1 */
    guint      serial, generation;
    gint64     started, dir_time;
    bool       working;             /* files are being written here */
    GPtrArray *files;               /* of TfFile */
    int        result;
} Listing;

static void listing_free(Listing *l)
{
    if (l->files)
        g_ptr_array_unref(l->files);
    vault_unref(l->vault);
    g_free(l->dir);
    g_free(l->select);
    folder_unref(l->f);
    g_free(l);
}

/* Changes the list only where the folder changed, which keeps the selection,
 * the scroll position and the pictures. */
static void merge_files(Folder *f, GPtrArray *files)
{
    GListModel *m = G_LIST_MODEL(f->store);
    guint n = g_list_model_get_n_items(m);
    g_autoptr(GHashTable) old = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GPtrArray) now = g_ptr_array_new();
    g_autoptr(GPtrArray) added = g_ptr_array_new();
    bool reorder = false;
    for (guint i = 0; i < n; i++) {
        TfFile *one = g_list_model_get_item(m, i);
        g_hash_table_insert(old, one->path, one);
        g_object_unref(one);        /* the store has it */
    }
    for (guint i = 0; i < files->len; i++) {
        TfFile *one = files->pdata[i], *o = g_hash_table_lookup(old, one->path);
        if (o && o->kind == one->kind) {
            reorder |= tf_file_update(o, one);
            g_hash_table_remove(old, one->path);
            g_ptr_array_add(now, o);
        } else {
            g_ptr_array_add(now, one);
            g_ptr_array_add(added, one);
        }
    }
    guint gone = g_hash_table_size(old);
    if (gone + added->len > 64) {
        for (guint i = 0; i < now->len; i++)
            g_object_ref(now->pdata[i]);
        g_list_store_splice(f->store, 0, n, now->pdata, now->len);
        for (guint i = 0; i < now->len; i++)
            g_object_unref(now->pdata[i]);
    } else {
        for (guint i = n; gone && i-- > 0;) {
            g_autoptr(TfFile) one = g_list_model_get_item(m, i);
            if (g_hash_table_lookup(old, one->path) == one) {
                g_list_store_remove(f->store, i);
                gone--;
            }
        }
        if (added->len)
            g_list_store_splice(f->store, g_list_model_get_n_items(m), 0,
                                added->pdata, added->len);
    }
    if (reorder && settings.sort_key != SORT_NAME)
        f->funcs.reorder(f->data);
}

static void loading_done(Folder *f)
{
    f->loading = f->slow = false;
    g_clear_handle_id(&f->loading_timer, g_source_remove);
}

static void not_listed(Folder *f, const Listing *l)
{
    if (l->result == -ENOENT && !g_str_equal(l->dir, "/")) {
        /* Deleted while we were in it. */
        g_autofree char *up = vault_path_parent(l->dir);
        folder_show(f, up, NULL);
        return;
    }
    if (f->dir && (f->query || !g_str_equal(f->dir, l->dir))) {
        g_autofree char *name = display_name(vault_path_name(l->dir));
        toast("“%s” cannot be opened: %s", name, error_text(l->result));
    } else if (l->result != -ENODEV) {
        g_list_store_remove_all(f->store);
        g_free(f->unreadable);
        f->unreadable = g_strdup(error_advice(l->result));
    }
    changed(f);
}

static void add_to_history(Folder *f, const Listing *l)
{
    Place *p = here(f);
    if (p && g_str_equal(p->dir, l->dir))
        return;
    if (p) {
        /* What was opened is what is selected on the way back. */
        g_autofree char *up = vault_path_parent(l->dir);
        if (!p->selected && g_str_equal(up, p->dir))
            p->selected = g_strdup(l->dir);
        g_ptr_array_set_size(f->history, (int)++f->at);
    }
    p = g_new0(Place, 1);
    p->dir = g_strdup(l->dir);
    g_ptr_array_add(f->history, p);
}

static void show_listing(Folder *f, Listing *l)
{
    loading_done(f);
    f->load_end = g_get_monotonic_time();
    f->load_cost = f->load_end - l->started;
    f->generation = l->generation;
    f->dir_time = l->dir_time;
    if (l->result) {
        not_listed(f, l);
        return;
    }
    const bool elsewhere = f->query || g_strcmp0(f->dir, l->dir);
    g_free(f->dir);
    f->dir = g_strdup(l->dir);
    g_clear_pointer(&f->query, g_free);
    g_clear_pointer(&f->unreadable, g_free);
    if (l->to >= 0 && l->to < (int)f->history->len)
        f->at = (guint)l->to;
    if (elsewhere) {
        add_to_history(f, l);
        g_list_store_splice(f->store, 0, g_list_model_get_n_items(G_LIST_MODEL(f->store)),
                            l->files->pdata, l->files->len);
    } else {
        merge_files(f, l->files);
    }
    mark_cut(f);
    changed(f);
    f->funcs.arrived(l->select, elsewhere, f->data);
    space_start(f);
    sizes_start(f);
}

static void listed(gpointer data)
{
    Listing *l = data;
    if (!l->f->closed && l->serial == l->f->serial)
        show_listing(l->f, l);
    listing_free(l);
}

/* Files are written under such a name until they are complete. Only if nothing is being
 * written, one is worth to be seen: it was left by a crash. */
static bool is_unfinished(const char *name)
{
    const char *rest = g_str_has_prefix(name, ".tuxfs-") ? name + strlen(".tuxfs-") : "";
    return strspn(rest, "0123456789abcdef") == 16 &&
           (g_str_equal(rest + 16, ".part") || g_str_equal(rest + 16, ".tmp"));
}

static gint64 time_of(Vault *v, const char *dir)
{
    struct stat st;
    return vault_stat(v, dir, &st) ? 0
           : st.st_mtim.tv_sec * G_GINT64_CONSTANT(1000000000) + st.st_mtim.tv_nsec;
}

static void list_run(gpointer data)
{
    Listing *l = data;
    GPtrArray *entries = NULL;
    l->generation = vault_generation(l->vault);
    l->dir_time = time_of(l->vault, l->dir);
    l->result = vault_list(l->vault, l->dir, true, &entries);
    if (l->result)
        return;
    l->files = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < entries->len; i++) {
        const VaultEntry *e = entries->pdata[i];
        if (!l->working || !is_unfinished(e->name))
            g_ptr_array_add(l->files, tf_file_new(l->dir, e, NULL));
    }
    g_ptr_array_unref(entries);
}

static gboolean loading_slowly(gpointer data)
{
    Folder *f = data;
    f->loading_timer = 0;
    f->slow = true;
    changed(f);
    return G_SOURCE_REMOVE;
}

static void stop_work(Folder *f)
{
    if (f->work)
        g_cancellable_cancel(f->work);
    g_clear_object(&f->work);
}

static void load(Folder *f, const char *dir, const char *select, int to)
{
    Listing *l = g_new0(Listing, 1);
    stop_work(f);
    l->f = folder_ref(f);
    l->vault = vault_ref(f->vault);
    l->dir = g_strdup(dir);
    l->select = g_strdup(select);
    l->to = to;
    l->serial = ++f->serial;
    l->started = g_get_monotonic_time();
    l->working = activity_running(f->tv);
    f->loading = true;
    if (!f->loading_timer && !f->slow && g_strcmp0(dir, f->dir))
        f->loading_timer = g_timeout_add(250, loading_slowly, f);
    run_async(list_run, listed, l);
}

/* ---- going around ------------------------------------------------------------------ */

static void remember(Folder *f, const char *selected)
{
    Place *p = here(f);
    if (p) {
        char *copy = g_strdup(selected);
        g_free(p->selected);
        p->selected = copy;
    }
}

void folder_show(Folder *f, const char *dir, const char *select)
{
    load(f, dir, select, -1);
}

void folder_go(Folder *f, const char *dir, const char *selected)
{
    remember(f, selected);
    load(f, dir, NULL, -1);
}

bool folder_can_step(Folder *f, int step)
{
    int to = (int)f->at + step;
    return to >= 0 && to < (int)f->history->len;
}

void folder_step(Folder *f, int step, const char *selected)
{
    if (!folder_can_step(f, step))
        return;
    if (selected)
        remember(f, selected);
    const Place *p = f->history->pdata[(int)f->at + step];
    load(f, p->dir, p->selected, (int)f->at + step);
}

void folder_up(Folder *f)
{
    if (!f->dir || g_str_equal(f->dir, "/"))
        return;
    g_autofree char *up = vault_path_parent(f->dir);
    load(f, up, f->dir, -1);
}

void folder_go_above(Folder *f, const char *dir, const char *selected)
{
    if (!f->dir)
        return;
    if (g_str_equal(dir, f->dir)) {
        load(f, dir, NULL, -1);     /* also the way out of a search */
        return;
    }
    remember(f, selected);
    g_autofree char *from = g_strdup(f->dir);
    while (!g_str_equal(from, "/")) {
        char *up = vault_path_parent(from);
        if (g_str_equal(up, dir)) {
            g_free(up);
            break;
        }
        g_free(from);
        from = up;
    }
    load(f, dir, from, -1);
}

/* ======================================================================== */
/* What is in the folders                                                    */
/* ======================================================================== */

typedef struct {
    Folder    *f;
    Vault     *vault;
    GPtrArray *folders;             /* of TfFile */
    bool       add_up;              /* and not just count the items */
    GCancellable *cancel;
} Sizes;

typedef struct {
    TfFile *file;
    int     items;
    bool    size_known;
    guint64 size;
} FolderSize;

static void sizes_free(Sizes *s)
{
    g_ptr_array_unref(s->folders);
    g_object_unref(s->cancel);
    vault_unref(s->vault);
    folder_unref(s->f);
    g_free(s);
}

static guint64 tree_size(Vault *v, const char *path, GCancellable *cancel)
{
    GPtrArray *l;
    guint64 sum = 0;
    if (g_cancellable_is_cancelled(cancel) || vault_list(v, path, true, &l))
        return 0;
    for (guint i = 0; i < l->len; i++) {
        const VaultEntry *e = l->pdata[i];
        if (S_ISREG(e->st.st_mode)) {
            sum += (guint64)e->st.st_size;
        } else if (S_ISDIR(e->st.st_mode)) {
            g_autofree char *p = vault_path_join(path, e->name);
            sum += tree_size(v, p, cancel);
        }
    }
    g_ptr_array_unref(l);
    return sum;
}

static gboolean folder_size_known(gpointer data)
{
    FolderSize *s = data;
    TfFile *one = s->file;
    bool new_size = s->size_known && (!one->size_known || one->size != s->size);
    if (new_size || one->items != s->items) {
        one->items = s->items;
        if (s->size_known) {
            one->size = s->size;
            one->size_known = true;
        }
        tf_file_changed(one);
    }
    g_object_unref(s->file);
    g_free(s);
    return G_SOURCE_REMOVE;
}

static void sizes_run(gpointer data)
{
    Sizes *s = data;
    guint n = s->folders->len;
    g_autofree int *items = g_new(int, n);
    /* Counting is quick, so all of that comes first. */
    for (guint i = 0; i < (s->add_up ? 2 * n : n); i++) {
        TfFile *one = s->folders->pdata[i % n];
        FolderSize r = {one, -1, i >= n, 0};
        if (i < n) {
            GPtrArray *l;
            if (vault_list(s->vault, one->path, false, &l))
                l = NULL;
            items[i] = l ? (int)l->len : -1;
            g_clear_pointer(&l, g_ptr_array_unref);
        } else {
            r.size = tree_size(s->vault, one->path, s->cancel);
        }
        r.items = items[i % n];
        if (g_cancellable_is_cancelled(s->cancel))
            break;
        g_object_ref(one);
        /* Same priority as sizes_done(), which has to come after these. */
        g_idle_add_full(G_PRIORITY_DEFAULT, folder_size_known,
                        g_memdup2(&r, sizeof r), NULL);
    }
}

static void sizes_done(gpointer data)
{
    Sizes *s = data;
    if (!s->f->closed && !g_cancellable_is_cancelled(s->cancel)) {
        if (settings.sort_key == SORT_SIZE)
            s->f->funcs.reorder(s->f->data);
        changed(s->f);
    }
    sizes_free(s);
}

static int by_name(gconstpointer a, gconstpointer b)
{
    return tf_file_compare(*(TfFile *const *)a, *(TfFile *const *)b, SORT_NAME);
}

static void sizes_start(Folder *f)
{
    if (!settings.folder_sizes && !settings.details)
        return;
    GListModel *m = G_LIST_MODEL(f->store);
    Sizes *s = g_new0(Sizes, 1);
    s->add_up = settings.folder_sizes;
    s->folders = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < g_list_model_get_n_items(m); i++) {
        TfFile *one = g_list_model_get_item(m, i);
        if (one->kind == FILE_FOLDER)
            g_ptr_array_add(s->folders, one);
        else
            g_object_unref(one);
    }
    g_ptr_array_sort(s->folders, by_name);
    s->f = folder_ref(f);
    s->vault = vault_ref(f->vault);
    s->cancel = g_cancellable_new();
    if (!s->folders->len) {
        sizes_free(s);
        return;
    }
    g_set_object(&f->work, s->cancel);
    run_async(sizes_run, sizes_done, s);
}

/* ---- free space ------------------------------------------------------------------- */

typedef struct {
    Folder *f;
    Vault  *vault;
    struct statvfs st;
    int     result;
} Space;

static void space_run(gpointer data)
{
    Space *s = data;
    s->result = vault_statvfs(s->vault, &s->st);
}

static void space_done(gpointer data)
{
    Space *s = data;
    if (!s->result && !s->f->closed) {
        g_autofree char *size = format_size((guint64)s->st.f_bavail * s->st.f_frsize);
        g_free(s->f->space);
        s->f->space = g_strdup_printf("%s free", size);
        changed(s->f);
    }
    vault_unref(s->vault);
    folder_unref(s->f);
    g_free(s);
}

static void space_start(Folder *f)
{
    Space *s = g_new0(Space, 1);
    s->f = folder_ref(f);
    s->vault = vault_ref(f->vault);
    run_async(space_run, space_done, s);
}

/* ======================================================================== */
/* Searching                                                                 */
/* ======================================================================== */

typedef struct {
    Folder    *f;
    Vault     *vault;
    char      *dir, *needle;        /* see comparable() */
    bool       plain;               /* it has no accents, so names need not match those */
    GRegex    *regex;
    guint      serial, found;
    GCancellable *cancel;
} Search;

typedef struct {
    Folder    *f;
    guint      serial;
    GPtrArray *files;
} Found;

static void search_free(Search *s)
{
    if (s->regex)
        g_regex_unref(s->regex);
    g_object_unref(s->cancel);
    vault_unref(s->vault);
    g_free(s->dir);
    g_free(s->needle);
    folder_unref(s->f);
    g_free(s);
}

static gboolean found_some(gpointer data)
{
    Found *n = data;
    if (!n->f->closed && n->serial == n->f->serial) {
        g_list_store_splice(n->f->store, g_list_model_get_n_items(G_LIST_MODEL(n->f->store)),
                            0, n->files->pdata, n->files->len);
        mark_cut(n->f);
        changed(n->f);
    }
    g_ptr_array_unref(n->files);
    g_free(n);
    return G_SOURCE_REMOVE;
}

static void hand_over(Search *s, GPtrArray **files)
{
    if (!(*files)->len)
        return;
    Found *n = g_new(Found, 1);
    *n = (Found){s->f, s->serial, *files};
    /* The search still holds the folder when this runs: idle callbacks of the
     * same priority run in order, and search_done() comes last. */
    g_idle_add_full(G_PRIORITY_DEFAULT, found_some, n, NULL);
    *files = g_ptr_array_new_with_free_func(g_object_unref);
}

/* "É" can be one character or two, depending on where a file comes from. Also without a
 * difference between capital and small letters, or even without accents. */
static char *comparable(const char *text, bool plain)
{
    g_autofree char *folded = g_utf8_casefold(text, -1);
    char *s = g_utf8_normalize(folded, -1, plain ? G_NORMALIZE_ALL : G_NORMALIZE_ALL_COMPOSE);
    if (!plain)
        return s;
    char *to = s;
    for (const char *c = s; *c; c = g_utf8_next_char(c)) {
        size_t n = (size_t)(g_utf8_next_char(c) - c);
        if (g_unichar_type(g_utf8_get_char(c)) == G_UNICODE_NON_SPACING_MARK)
            continue;
        memmove(to, c, n);
        to += n;
    }
    *to = 0;
    return s;
}

static bool matches(const Search *s, const char *name)
{
    g_autofree char *shown = display_name(name);
    if (s->regex) {
        g_autofree char *composed = g_utf8_normalize(shown, -1, G_NORMALIZE_DEFAULT_COMPOSE);
        return g_regex_match(s->regex, composed, 0, NULL);
    }
    g_autofree char *text = comparable(shown, s->plain);
    return strstr(text, s->needle) != NULL;
}

static void search_run(gpointer data)
{
    Search *s = data;
    GQueue todo = G_QUEUE_INIT;
    GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
    gint64 last = g_get_monotonic_time();
    size_t base = strlen(s->dir);
    char *dir;
    g_queue_push_tail(&todo, g_strdup(s->dir));
    while ((dir = g_queue_pop_head(&todo))) {
        GPtrArray *l = NULL;
        if (!g_cancellable_is_cancelled(s->cancel) && s->found < SEARCH_LIMIT &&
            !vault_list(s->vault, dir, true, &l)) {
            /* Relative to where the search began. */
            const char *rest = dir + (base > 1 ? base : 0);
            g_autofree char *place = display_name(*rest == '/' ? rest + 1 : rest);
            for (guint i = 0; i < l->len; i++) {
                const VaultEntry *e = l->pdata[i];
                if (matches(s, e->name) && s->found < SEARCH_LIMIT) {
                    g_ptr_array_add(files, tf_file_new(dir, e, place));
                    s->found++;
                }
                if (S_ISDIR(e->st.st_mode))
                    g_queue_push_tail(&todo, vault_path_join(dir, e->name));
            }
            g_ptr_array_unref(l);
        }
        g_free(dir);
        if (g_get_monotonic_time() - last > 100000) {
            hand_over(s, &files);
            last = g_get_monotonic_time();
        }
    }
    hand_over(s, &files);
    g_ptr_array_unref(files);
}

static void search_done(gpointer data)
{
    Search *s = data;
    if (!s->f->closed && s->serial == s->f->serial) {
        loading_done(s->f);
        changed(s->f);
        if (s->found >= SEARCH_LIMIT)
            toast("Only the first %d matches are shown", SEARCH_LIMIT);
        s->f->funcs.found(s->f->data);
    }
    search_free(s);
}

bool folder_search(Folder *f, const char *text, GError **error)
{
    GRegex *regex = NULL;
    if (!f->dir)
        return true;
    if (!*text) {
        if (f->query)
            load(f, f->dir, NULL, -1);
        return true;
    }
    g_autofree char *composed = g_utf8_normalize(text, -1, G_NORMALIZE_DEFAULT_COMPOSE);
    if (settings.search_regex &&
        !(regex = g_regex_new(composed, G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, error)))
        return false;
    g_autofree char *query = g_strdup(text);    /* it may be the old one */
    stop_work(f);
    loading_done(f);
    g_free(f->query);
    f->query = g_steal_pointer(&query);
    f->loading = true;
    g_clear_pointer(&f->unreadable, g_free);
    g_list_store_remove_all(f->store);

    Search *s = g_new0(Search, 1);
    s->f = folder_ref(f);
    s->vault = vault_ref(f->vault);
    s->dir = g_strdup(f->dir);
    s->plain = g_str_is_ascii(f->query);
    s->needle = comparable(f->query, s->plain);
    s->regex = regex;
    s->serial = ++f->serial;
    s->cancel = g_cancellable_new();
    g_set_object(&f->work, s->cancel);
    run_async(search_run, search_done, s);
    changed(f);
    return true;
}

void folder_refresh(Folder *f)
{
    if (f->query)
        folder_search(f, f->query, NULL);
    else if (f->dir)
        load(f, f->dir, NULL, -1);
}

/* ======================================================================== */
/* Making and renaming                                                       */
/* ======================================================================== */

typedef struct {
    Folder  *f;
    MakeKind kind;
    Vault   *vault;
    char    *path, *to;             /* path: to be renamed, or NULL */
    int      result;
} Quick;

static void quick_run(gpointer data)
{
    Quick *q = data;
    VaultFile *file;
    if (q->path) {
        q->result = vault_rename(q->vault, q->path, q->to, RENAME_NOREPLACE);
    } else if (q->kind == MAKE_FOLDER) {
        q->result = vault_mkdir(q->vault, q->to, 0755);
    } else {
        q->result = vault_file_open(q->vault, q->to, O_WRONLY | O_CREAT | O_EXCL, 0644, &file);
        if (!q->result)
            q->result = vault_file_close(file);
    }
}

static void show_quick(Folder *f, const Quick *q)
{
    if (q->result) {
        g_autofree char *name = display_name(vault_path_name(q->to));
        if (q->result == -EEXIST)
            toast("“%s” already exists", name);
        else if (q->result == -ENAMETOOLONG)
            toast("That name is too long");
        else
            toast("“%s”: %s", name, error_text(q->result));
        return;
    }
    if (f->query) {
        folder_refresh(f);
        return;
    }
    g_autofree char *dir = vault_path_parent(q->to);
    if (!g_strcmp0(dir, f->dir))    /* else it has gone on to somewhere else */
        folder_show(f, dir, q->to);
    if (!q->path && q->kind == MAKE_FILE) {
        VaultEntry e = {(char *)vault_path_name(q->to), {.st_mode = S_IFREG | 0644}};
        g_autoptr(TfFile) file = tf_file_new(dir, &e, NULL);
        f->funcs.made(file, f->data);
    }
}

static void quick_done(gpointer data)
{
    Quick *q = data;
    if (!q->f->closed)
        show_quick(q->f, q);
    vault_unref(q->vault);
    g_free(q->path);
    g_free(q->to);
    folder_unref(q->f);
    g_free(q);
}

static void quick_start(Folder *f, MakeKind kind, const char *path, const char *dir,
                        const char *text)
{
    if (!*text)
        return;
    if (strchr(text, '/') || g_str_equal(text, ".") || g_str_equal(text, "..")) {
        toast("A name cannot contain “/” or be “.” or “..”");
        return;
    }
    Quick *q = g_new0(Quick, 1);
    q->f = folder_ref(f);
    q->kind = kind;
    q->vault = vault_ref(f->vault);
    q->path = g_strdup(path);
    q->to = vault_path_join(dir, text);
    run_async(quick_run, quick_done, q);
}

void folder_make(Folder *f, MakeKind kind, const char *text)
{
    if (f->dir)
        quick_start(f, kind, NULL, f->dir, text);
}

void folder_rename(Folder *f, const char *path, const char *text)
{
    g_autofree char *dir = vault_path_parent(path);
    if (!g_str_equal(text, vault_path_name(path)))
        quick_start(f, MAKE_FILE, path, dir, text);
}

int name_without_ending(const char *shown, bool folder)
{
    const char *dot = folder ? NULL : strrchr(shown, '.');
    return dot && dot != shown ? (int)g_utf8_pointer_to_offset(shown, dot) : -1;
}

/* ======================================================================== */
/* Noticing changes                                                          */
/* ======================================================================== */

typedef struct {
    Folder *f;
    Vault  *vault;
    char   *dir;
    gint64  time;
} Probe;

static void probe_run(gpointer data)
{
    Probe *p = data;
    p->time = time_of(p->vault, p->dir);
}

static void probe_done(gpointer data)
{
    Probe *p = data;
    Folder *f = p->f;
    if (!f->closed && !f->loading && !f->query && p->time && p->time != f->dir_time &&
        !g_strcmp0(p->dir, f->dir))
        load(f, f->dir, NULL, -1);
    vault_unref(p->vault);
    g_free(p->dir);
    folder_unref(f);
    g_free(p);
}

static gboolean poll_changes(gpointer data)
{
    Folder *f = data;
    if (vault_damage_count(f->vault) != f->damage ||
        vault_unwritten(f->vault) != f->unwritten) {
        f->damage = vault_damage_count(f->vault);
        f->unwritten = vault_unwritten(f->vault);
        tf_vault_changed(f->tv);    /* for vault_notes() */
    }
    if (!f->dir || f->loading || vault_is_locked(f->vault))
        return G_SOURCE_CONTINUE;
    /* Large folders are not read over and over while something is copied. */
    bool rested = g_get_monotonic_time() - f->load_end > 4 * f->load_cost;
    if (vault_generation(f->vault) != f->generation && rested) {
        if (!f->query) {
            load(f, f->dir, NULL, -1);
        } else if (!activity_running(f->tv)) {
            f->generation = vault_generation(f->vault);
            folder_refresh(f);
        }
    } else if (f->tv->type == VAULT_GOCRYPTFS && !f->query && ++f->ticks % 4 == 0 &&
               f->funcs.seen(f->data)) {
        /* Somebody else, such as a program that synchronises folders? */
        Probe *p = g_new0(Probe, 1);
        *p = (Probe){folder_ref(f), vault_ref(f->vault), g_strdup(f->dir), 0};
        run_async(probe_run, probe_done, p);
    }
    return G_SOURCE_CONTINUE;
}

void folders_refresh(const Vault *vault)
{
    for (GList *l = all; l; l = l->next)
        if (((Folder *)l->data)->vault == vault)
            folder_refresh(l->data);
}

/* Files that wait to be moved look different. */
static void mark_cut(Folder *f)
{
    GListModel *m = G_LIST_MODEL(f->store);
    const Parcel *clip = clip_get();
    bool ours = clip && clip->cut && clip->vault == f->vault;
    for (guint i = 0; i < g_list_model_get_n_items(m); i++) {
        g_autoptr(TfFile) one = g_list_model_get_item(m, i);
        bool cut = ours && parcel_has(clip, one->path);
        if (cut != one->cut) {
            one->cut = cut;
            tf_file_changed(one);
        }
    }
}

void folders_mark_cut(void)
{
    for (GList *l = all; l; l = l->next)
        mark_cut(l->data);
}

/* ======================================================================== */

void folder_settings_changed(Folder *f)
{
    GListModel *m = G_LIST_MODEL(f->store);
    for (guint i = 0; i < g_list_model_get_n_items(m); i++) {
        g_autoptr(TfFile) one = g_list_model_get_item(m, i);
        tf_file_want_thumb(one, f->vault);
        tf_file_changed(one);
    }
    f->funcs.reorder(f->data);
    if (!f->query)
        folder_refresh(f);
}

Folder *folder_new(TfVault *tv, const FolderFuncs *funcs, gpointer data)
{
    Folder *f = g_new0(Folder, 1);
    f->refs = 1;
    f->tv = g_object_ref(tv);
    f->vault = vault_ref(tv->vault);
    f->funcs = *funcs;
    f->data = data;
    f->store = g_list_store_new(TF_TYPE_FILE);
    f->history = g_ptr_array_new_with_free_func(place_free);
    f->damage = vault_damage_count(f->vault);
    f->unwritten = vault_unwritten(f->vault);
    f->poll_timer = g_timeout_add(1000, poll_changes, f);
    all = g_list_prepend(all, f);
    return f;
}

void folder_free(Folder *f)
{
    f->closed = true;
    all = g_list_remove(all, f);
    stop_work(f);
    g_clear_handle_id(&f->loading_timer, g_source_remove);
    g_clear_handle_id(&f->poll_timer, g_source_remove);
    g_list_store_remove_all(f->store);
    folder_unref(f);
}
