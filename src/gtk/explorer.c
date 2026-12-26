/* TuxFS - the files of an open vault.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * What they are comes from app/folder.c; this shows them. */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>

#include "app/play.h"
#include "ui.h"

struct Explorer {
    int         refs;               /* the page, and what comes later */
    bool        closed;
    TfVault    *tv;
    Vault      *vault;
    Folder     *folder;             /* NULL once closed */
    GtkWidget  *page, *files;       /* a stack, and its child "files" */
    GtkWidget  *back, *forward, *crumbs, *mount, *view_icon;
    GtkWidget  *banners, *searchbar, *entry, *regex;
    GtkWidget  *views, *list, *grid;
    GtkWidget  *note_icon, *note_title, *note_text;
    GtkWidget  *status, *space;
    GtkColumnViewColumn *columns[3];
    bool        applying_sort;
    GtkCustomSorter    *folders_first;
    GtkSelectionModel  *selection;
    guint       search_timer;
    bool        entered;            /* Return was pressed before it was found */
    bool        emptied;            /* the field, to look for something else */
    GSimpleActionGroup *actions;    /* "e.*"; belongs to the page */
    bool        sorted_down;        /* what the lists show now, see look_again() */
    int         sorted_by;
    Viewer     *viewer;
    GtkWidget  *drop_cell;          /* highlighted while dragging */
};

static void ex_open(Explorer *ex, TfFile *f, FileKind as);
static void update_checks(Explorer *ex);
static void update_crumbs(Explorer *ex);
static void update_status(Explorer *ex);
static void search_open(Explorer *ex);
static void search_typed(GtkEditable *entry, gpointer data);

const char *file_kind_icon(FileKind k)
{
    static const char *const icons[] = {
        [FILE_FOLDER] = ICON("folder"), [FILE_IMAGE] = ICON("image"),
        [FILE_VIDEO] = ICON("video"),   [FILE_AUDIO] = ICON("audio"),
        [FILE_TEXT] = ICON("text"),     [FILE_PDF] = ICON("pdf"),
        [FILE_ARCHIVE] = ICON("archive"), [FILE_LINK] = ICON("link"),
        [FILE_OTHER] = ICON("file")};
    return icons[k];
}

static Explorer *ex_ref(Explorer *ex)
{
    ex->refs++;
    return ex;
}

static void ex_unref(Explorer *ex)
{
    if (--ex->refs)
        return;
    g_clear_object(&ex->folders_first);
    g_clear_object(&ex->selection);
    vault_unref(ex->vault);
    g_object_unref(ex->tv);
    g_free(ex);
}

Explorer *explorer_of(GtkWidget *page)
{
    return g_object_get_data(G_OBJECT(page), "explorer");
}

TfVault *explorer_vault(Explorer *ex)
{
    return ex->tv;
}

Viewer *explorer_viewer(Explorer *ex)
{
    return ex->viewer;
}

/* ======================================================================== */
/* Selection                                                                 */
/* ======================================================================== */

static GPtrArray *selected_files(Explorer *ex)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_object_unref);
    GtkBitset *set = gtk_selection_model_get_selection(ex->selection);
    GtkBitsetIter it;
    guint pos;
    for (gboolean ok = gtk_bitset_iter_init_first(&it, set, &pos); ok;
         ok = gtk_bitset_iter_next(&it, &pos))
        g_ptr_array_add(a, g_list_model_get_item(G_LIST_MODEL(ex->selection), pos));
    gtk_bitset_unref(set);
    return a;
}

static TfFile *only_selected(Explorer *ex)
{
    g_autoptr(GPtrArray) a = selected_files(ex);
    return a->len == 1 ? g_object_ref(a->pdata[0]) : NULL;
}

/* Its path, or NULL if there is not exactly one. */
static char *selected_path(Explorer *ex)
{
    g_autoptr(TfFile) f = only_selected(ex);
    return f ? g_strdup(f->path) : NULL;
}

static void reveal(Explorer *ex, guint pos, bool focus)
{
    GtkWidget *w = ex->grid;
#if GTK_CHECK_VERSION(4, 12, 0)
    GtkListScrollFlags how = focus ? GTK_LIST_SCROLL_FOCUS : GTK_LIST_SCROLL_NONE;
    if (settings.grid)
        gtk_grid_view_scroll_to(GTK_GRID_VIEW(ex->grid), pos, how, NULL);
    else
        gtk_column_view_scroll_to(GTK_COLUMN_VIEW(ex->list), pos, NULL, how, NULL);
#endif
    /* What takes the keyboard in a column view is the list inside of it. */
    if (!settings.grid)
        for (w = gtk_widget_get_first_child(ex->list); w && !GTK_IS_LIST_VIEW(w);)
            w = gtk_widget_get_next_sibling(w);
#if !GTK_CHECK_VERSION(4, 12, 0)
    if (w)
        gtk_widget_activate_action(w, "list.scroll-to-item", "u", pos);
#endif
    /* Scrolling only chose the item that gets the focus. */
    if (w && focus && !ex->viewer && gtk_widget_get_mapped(ex->page))
        gtk_widget_grab_focus(w);
}

static bool select_path(Explorer *ex, const char *path, bool focus)
{
    GListModel *m = G_LIST_MODEL(ex->selection);
    for (guint i = 0; path && i < g_list_model_get_n_items(m); i++) {
        g_autoptr(TfFile) f = g_list_model_get_item(m, i);
        if (g_str_equal(f->path, path)) {
            gtk_selection_model_select_item(ex->selection, i, TRUE);
            reveal(ex, i, focus);
            return true;
        }
    }
    return false;
}

GPtrArray *explorer_playlist(Explorer *ex, FileKind kind)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
    GListModel *m = G_LIST_MODEL(ex->selection);
    for (guint i = 0; i < g_list_model_get_n_items(m); i++) {
        g_autoptr(TfFile) f = g_list_model_get_item(m, i);
        if (f->kind == kind)
            g_ptr_array_add(a, g_strdup(f->path));
    }
    return a;
}

/* ======================================================================== */
/* Sorting                                                                   */
/* ======================================================================== */

static int by_folder(gconstpointer a, gconstpointer b, gpointer data)
{
    return tf_file_by_folder(a, b);
}

static int by_key(gconstpointer a, gconstpointer b, gpointer key)
{
    return tf_file_compare(a, b, (SortKey)GPOINTER_TO_INT(key));
}

static void apply_sort(Explorer *ex)
{
    GtkColumnView *view = GTK_COLUMN_VIEW(ex->list);
    ex->applying_sort = true;
    /* A column sorted by before would stay as second criterion and keep its arrow. */
    gtk_column_view_sort_by_column(view, NULL, GTK_SORT_ASCENDING);
    gtk_column_view_sort_by_column(view, ex->columns[settings.sort_key],
                                   settings.sort_descending
                                       ? GTK_SORT_DESCENDING : GTK_SORT_ASCENDING);
    ex->applying_sort = false;
    ex->sorted_by = settings.sort_key;
    ex->sorted_down = settings.sort_descending;
    gtk_sorter_changed(GTK_SORTER(ex->folders_first), GTK_SORTER_CHANGE_DIFFERENT);
}

static void sort_changed(GtkSorter *s, GtkSorterChange change, gpointer data)
{
    Explorer *ex = data;
    if (ex->applying_sort)
        return;
    GtkColumnViewSorter *cs = GTK_COLUMN_VIEW_SORTER(s);
    GtkColumnViewColumn *c = gtk_column_view_sorter_get_primary_sort_column(cs);
    for (int i = 0; i < 3; i++)
        if (c == ex->columns[i])
            settings.sort_key = i;
    settings.sort_descending = gtk_column_view_sorter_get_primary_sort_order(cs) ==
                               GTK_SORT_DESCENDING;
    ex->sorted_by = settings.sort_key;
    ex->sorted_down = settings.sort_descending;
    settings_save();
    update_checks(ex);
    if (gtk_column_view_sorter_get_n_sort_columns(cs) > 1)
        apply_sort(ex);
}

/* ======================================================================== */
/* What the folder shows                                                     */
/* ======================================================================== */

static void folder_changed(gpointer data)
{
    static const char *const icons[] = {
        [FOLDER_EMPTY] = ICON("folder"), [FOLDER_NOT_FOUND] = ICON("search"),
        [FOLDER_UNREADABLE] = ICON("warning")};
    Explorer *ex = data;
    const char *title, *text;
    FolderState state = folder_state(ex->folder, &title, &text);
    if (state != FOLDER_FILES && state != FOLDER_LOADING) {
        gtk_image_set_from_icon_name(GTK_IMAGE(ex->note_icon), icons[state]);
        gtk_label_set_text(GTK_LABEL(ex->note_title), title);
        gtk_label_set_text(GTK_LABEL(ex->note_text), text);
    }
    gtk_stack_set_visible_child_name(GTK_STACK(ex->views),
                                     state == FOLDER_LOADING ? "loading"
                                     : state != FOLDER_FILES ? "note"
                                     : settings.grid ? "grid" : "list");
    gtk_label_set_text(GTK_LABEL(ex->space), folder_space(ex->folder));
    update_status(ex);
}

/* What was searched for must not stay in the field, or the next search would be added to
 * it. */
static void search_forget(Explorer *ex)
{
    g_clear_handle_id(&ex->search_timer, g_source_remove);
    ex->entered = false;
    g_signal_handlers_block_by_func(ex->entry, search_typed, ex);
    gtk_editable_set_text(GTK_EDITABLE(ex->entry), "");
    g_signal_handlers_unblock_by_func(ex->entry, search_typed, ex);
    gtk_widget_set_visible(ex->searchbar, FALSE);
}

static void folder_arrived(const char *select, bool elsewhere, gpointer data)
{
    Explorer *ex = data;
    const bool typing = ex->emptied;
    ex->emptied = false;
    if (elsewhere) {
        update_crumbs(ex);
        if (!typing)
            search_forget(ex);
    }
    /* Without this the keyboard would be left with a list that is gone. */
    if (select_path(ex, select, true) || !elsewhere || typing)
        return;
    if (g_list_model_get_n_items(G_LIST_MODEL(ex->selection)))
        reveal(ex, 0, true);
    else if (!ex->viewer)
        gtk_widget_grab_focus(ex->back);
}

static void folder_reorder(gpointer data)
{
    gtk_sorter_changed(GTK_SORTER(((Explorer *)data)->folders_first),
                       GTK_SORTER_CHANGE_DIFFERENT);
}

static void folder_made(TfFile *f, gpointer data)
{
    Explorer *ex = data;
    if (!ex->viewer)
        ex_open(ex, f, FILE_TEXT);
}

static bool folder_seen(gpointer data)
{
    return gtk_widget_get_mapped(((Explorer *)data)->page) &&
           gtk_window_is_active(main_window());
}

void explorer_focus(Explorer *ex)
{
    GtkBitset *set = gtk_selection_model_get_selection(ex->selection);
    if (ex->viewer)
        gtk_widget_grab_focus(ex->viewer->content);
    else
        reveal(ex, gtk_bitset_is_empty(set) ? 0 : gtk_bitset_get_minimum(set), true);
    gtk_bitset_unref(set);
}

void explorer_settings_changed(Explorer *ex)
{
    folder_settings_changed(ex->folder);
    update_checks(ex);
}

/* All vaults have the same settings for this, and only one of them was visible when they
 * were changed. */
static void look_again(GtkWidget *page, gpointer data)
{
    Explorer *ex = data;
    if (ex->sorted_by != settings.sort_key || ex->sorted_down != settings.sort_descending)
        apply_sort(ex);
    gtk_image_set_from_icon_name(GTK_IMAGE(ex->view_icon),
                                 settings.grid ? ICON("list") : ICON("grid"));
    update_checks(ex);
    folder_changed(ex);
}

/* ---- going around ------------------------------------------------------------------ */

static void go(Explorer *ex, const char *dir)
{
    g_autofree char *selected = selected_path(ex);
    folder_go(ex->folder, dir, selected);
}

static void go_history(Explorer *ex, int step)
{
    g_autofree char *selected = selected_path(ex);
    folder_step(ex->folder, step, selected);
}

/* ---- searching ---------------------------------------------------------------------- */

/* From the search box into the list. A single match is what was meant. */
static void to_matches(Explorer *ex, bool open)
{
    guint n = g_list_model_get_n_items(G_LIST_MODEL(ex->selection));
    ex->entered = false;
    if (!n)
        return;
    gtk_selection_model_select_item(ex->selection, 0, TRUE);
    reveal(ex, 0, true);
    if (open && n == 1) {
        g_autoptr(TfFile) f = g_list_model_get_item(G_LIST_MODEL(ex->selection), 0);
        ex_open(ex, f, f->kind);
    }
}

static void search_start(Explorer *ex)
{
    const char *text = gtk_editable_get_text(GTK_EDITABLE(ex->entry));
    g_autoptr(GError) e = NULL;
    ex->emptied = !*text && folder_query(ex->folder);
    if (folder_search(ex->folder, text, &e))
        gtk_widget_remove_css_class(ex->entry, "error");
    else
        gtk_widget_add_css_class(ex->entry, "error");
    gtk_widget_set_tooltip_text(ex->entry, e ? e->message : NULL);
}

static gboolean search_now(gpointer data)
{
    Explorer *ex = data;
    ex->search_timer = 0;
    search_start(ex);
    return G_SOURCE_REMOVE;
}

static void search_typed(GtkEditable *entry, gpointer data)
{
    Explorer *ex = data;
    if (!folder_dir(ex->folder))
        return;
    if (*gtk_editable_get_text(entry))
        gtk_widget_set_visible(ex->searchbar, TRUE);
    ex->entered = false;
    g_clear_handle_id(&ex->search_timer, g_source_remove);
    ex->search_timer = g_timeout_add(200, search_now, ex);
}

static void search_entered(GtkSearchEntry *entry, gpointer data)
{
    Explorer *ex = data;
    if (!*gtk_editable_get_text(GTK_EDITABLE(entry)))
        return;
    if (ex->search_timer) {
        g_clear_handle_id(&ex->search_timer, g_source_remove);
        search_start(ex);
    }
    if (folder_busy(ex->folder))
        ex->entered = true;
    else if (folder_query(ex->folder))
        to_matches(ex, true);
}

static void folder_found(gpointer data)
{
    Explorer *ex = data;
    if (ex->entered)
        to_matches(ex, true);
}

static gboolean search_key(GtkEventControllerKey *c, guint key, guint code,
                           GdkModifierType state, gpointer data)
{
    Explorer *ex = data;
    if ((key != GDK_KEY_Down && key != GDK_KEY_KP_Down) || folder_busy(ex->folder))
        return GDK_EVENT_PROPAGATE;
    to_matches(ex, false);
    return GDK_EVENT_STOP;
}

static void search_close(Explorer *ex)
{
    search_forget(ex);
    if (folder_query(ex->folder))
        folder_search(ex->folder, "", NULL);
    else
        reveal(ex, 0, true);
}

static void search_open(Explorer *ex)
{
    gtk_widget_set_visible(ex->searchbar, TRUE);
    gtk_widget_grab_focus(ex->entry);
}

static void regex_toggled(GtkToggleButton *b, gpointer data)
{
    settings.search_regex = gtk_toggle_button_get_active(b);
    settings_save();
    search_start(data);
}

/* ======================================================================== */
/* Clipboard and dragging                                                    */
/* ======================================================================== */

#define TF_TYPE_PARCEL (parcel_get_type())
static GType parcel_get_type(void);
G_DEFINE_BOXED_TYPE(Parcel, parcel, parcel_ref, parcel_unref)

static Parcel *selected_parcel(Explorer *ex, bool cut)
{
    g_autoptr(GPtrArray) files = selected_files(ex);
    g_auto(GStrv) paths = files_paths(files);
    return parcel_new(ex->tv, paths, cut);
}

static GdkContentProvider *content_of(const Parcel *p)
{
    GdkContentProvider *own = gdk_content_provider_new_typed(TF_TYPE_PARCEL, p);
    g_auto(GStrv) outside = parcel_outside(p);
    if (!outside)
        return own;
    g_autoptr(GPtrArray) files = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; outside[i]; i++)
        g_ptr_array_add(files, g_file_new_for_path(outside[i]));
    GdkFileList *list = gdk_file_list_new_from_array((GFile **)files->pdata, files->len);
    GdkContentProvider *both[] = {
        own, gdk_content_provider_new_typed(GDK_TYPE_FILE_LIST, list)};
    g_boxed_free(GDK_TYPE_FILE_LIST, list);
    return gdk_content_provider_new_union(both, 2);
}

static void clipboard_changed(GdkClipboard *c, gpointer data)
{
    if (!gdk_content_formats_contain_gtype(gdk_clipboard_get_formats(c), TF_TYPE_PARCEL))
        clip_set(NULL);
}

static void to_clipboard(Explorer *ex, bool cut)
{
    char n[32];
    Parcel *p = selected_parcel(ex, cut);
    if (*p->paths && !(cut && vault_read_only(ex->vault))) {
        g_autoptr(GdkContentProvider) content = content_of(p);
        gdk_clipboard_set_content(gtk_widget_get_clipboard(ex->page), content);
        clip_set(p);
        toast(cut ? "%s ready to be moved" : "%s copied",
              format_items(g_strv_length(p->paths), n));
    }
    parcel_unref(p);
}

static bool can_paste(Explorer *ex)
{
    GdkContentFormats *f =
        gdk_clipboard_get_formats(gtk_widget_get_clipboard(ex->page));
    return !vault_read_only(ex->vault) &&
           (gdk_content_formats_contain_gtype(f, TF_TYPE_PARCEL) ||
            gdk_content_formats_contain_gtype(f, GDK_TYPE_FILE_LIST));
}

typedef struct {
    Explorer *ex;
    char     *dest;
} Paste;

static void files_pasted(GObject *src, GAsyncResult *res, gpointer data)
{
    Paste *p = data;
    const GValue *v =
        gdk_clipboard_read_value_finish(GDK_CLIPBOARD(src), res, NULL);
    if (v && !p->ex->closed) {
        GSList *files = gdk_file_list_get_files(g_value_get_boxed(v));
        files_import(p->ex->tv, files, p->dest);
        g_slist_free(files);
    }
    ex_unref(p->ex);
    g_free(p->dest);
    g_free(p);
}

static void paste(Explorer *ex, const char *dest)
{
    GdkClipboard *cb = gtk_widget_get_clipboard(ex->page);
    if (!can_paste(ex) || folder_query(ex->folder))
        return;
    if (gdk_content_formats_contain_gtype(gdk_clipboard_get_formats(cb), TF_TYPE_PARCEL)) {
        if (!clip_get())
            return;
        Parcel *p = parcel_ref(clip_get());
        if (parcel_deliver(p, ex->tv, dest, p->cut, true) && p->cut)
            gdk_clipboard_set_content(cb, NULL);
        parcel_unref(p);
        return;
    }
    Paste *p = g_new(Paste, 1);
    *p = (Paste){ex_ref(ex), g_strdup(dest)};
    gdk_clipboard_read_value_async(cb, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT,
                                   NULL, files_pasted, p);
}

/* ---- cells: what the lists are made of ----------------------------------------- */

typedef struct {
    Explorer    *ex;
    GtkListItem *item;
    TfFile      *file;              /* a reference while bound */
    gulong       handler;
    GtkWidget   *box, *icon, *name, *details;
    bool         tile;
} Cell;

static Cell *cell_of(GtkWidget *w)
{
    return g_object_get_data(G_OBJECT(w), "cell");
}

/* The cell at a position in one of the views, or NULL. */
static Cell *cell_at(GtkWidget *view, double x, double y)
{
    GtkWidget *w = gtk_widget_pick(view, x, y, GTK_PICK_DEFAULT);
    for (; w && w != view; w = gtk_widget_get_parent(w)) {
        Cell *c = cell_of(w);
        if (c && c->file)
            return c;
    }
    return NULL;
}

static void cell_show(TfFile *f, Cell *c)
{
    static const char *const classes[] = {
        [FILE_FOLDER] = "k-folder", [FILE_IMAGE] = "k-image",
        [FILE_VIDEO] = "k-video", [FILE_AUDIO] = "k-audio",
        [FILE_TEXT] = "k-text", [FILE_PDF] = "k-pdf",
        [FILE_ARCHIVE] = "k-archive", [FILE_LINK] = "k-link",
        [FILE_OTHER] = "k-other"};
    GtkImage *icon = GTK_IMAGE(c->icon);
    for (guint i = 0; i < G_N_ELEMENTS(classes); i++)
        gtk_widget_remove_css_class(c->icon, classes[i]);
    if (f->thumb && settings.thumbnails) {
        gtk_image_set_from_paintable(icon, GDK_PAINTABLE(f->thumb));
        gtk_image_set_pixel_size(icon, c->tile ? 96 : 32);
        gtk_widget_add_css_class(c->icon, c->tile ? "thumb" : "small-thumb");
    } else {
        gtk_image_set_from_icon_name(icon, file_kind_icon(f->kind));
        gtk_image_set_pixel_size(icon, c->tile ? 56 : 22);
        gtk_widget_add_css_class(c->icon, classes[f->kind]);
        gtk_widget_remove_css_class(c->icon, c->tile ? "thumb" : "small-thumb");
    }
    if (f->cut)
        gtk_widget_add_css_class(c->box, "cut");
    else
        gtk_widget_remove_css_class(c->box, "cut");
    /* Visible even while empty, or everything would jump once it is known. */
    g_autofree char *details = tf_file_details(f, !c->tile);
    gtk_label_set_text(GTK_LABEL(c->details), details);
    gtk_widget_set_visible(c->details, settings.details || *details);
}

/* Whether there is something to take hold of at x: the picture or the name, but not
 * the empty space that follows in the list. */
static bool on_contents(Cell *c, double x)
{
    int name, details;
    if (c->tile)
        return true;
    pango_layout_get_pixel_size(gtk_label_get_layout(GTK_LABEL(c->name)), &name, NULL);
    pango_layout_get_pixel_size(gtk_label_get_layout(GTK_LABEL(c->details)), &details,
                                NULL);
    return x < 32 + 11 + 10 + MAX(name, details) + 12;
}

static GdkContentProvider *drag_prepare(GtkDragSource *src, double x, double y,
                                        gpointer data)
{
    Cell *c = data;
    Explorer *ex = c->ex;
    if (!c->file || !on_contents(c, x))
        return NULL;
    guint pos = gtk_list_item_get_position(c->item);
    if (!gtk_selection_model_is_selected(ex->selection, pos))
        gtk_selection_model_select_item(ex->selection, pos, TRUE);
    Parcel *p = selected_parcel(ex, false);
    GdkContentProvider *content = content_of(p);
    parcel_unref(p);
    return content;
}

static void drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data)
{
    Cell *c = data;
    GtkBitset *set = gtk_selection_model_get_selection(c->ex->selection);
    guint64 n = gtk_bitset_get_size(set);
    char text[32];
    gtk_bitset_unref(set);
    GtkWidget *l = gtk_label_new(n == 1 && c->file ? c->file->shown
                                                   : format_items((guint)n, text));
    gtk_widget_add_css_class(l, "dragged");
    gtk_drag_icon_set_child(GTK_DRAG_ICON(gtk_drag_icon_get_for_drag(drag)), l);
    gdk_drag_set_hotspot(drag, -14, -10);
}

static void name_setup(GtkSignalListItemFactory *factory, GtkListItem *item,
                       gpointer data)
{
    Cell *c = g_new0(Cell, 1);
    c->ex = data;
    c->item = item;
    c->tile = g_object_get_data(G_OBJECT(factory), "tile") != NULL;
    c->icon = gtk_image_new();
    if (c->tile) {
        c->box = vbox(4);
        c->name = gtk_label_new(NULL);
        gtk_label_set_wrap(GTK_LABEL(c->name), TRUE);
        gtk_label_set_wrap_mode(GTK_LABEL(c->name), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_lines(GTK_LABEL(c->name), 2);
        gtk_label_set_ellipsize(GTK_LABEL(c->name), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_justify(GTK_LABEL(c->name), GTK_JUSTIFY_CENTER);
        gtk_label_set_max_width_chars(GTK_LABEL(c->name), 14);
        gtk_widget_set_valign(c->name, GTK_ALIGN_START);
        gtk_widget_set_size_request(c->icon, 96, 96);
        gtk_widget_set_size_request(c->box, 128, -1);
        gtk_widget_add_css_class(c->box, "tile");
        GtkWidget *text = vbox(1);
        c->details = gtk_label_new(NULL);
        gtk_widget_add_css_class(c->details, "caption");
        box_add(text, c->name, c->details, NULL);
        box_add(c->box, c->icon, text, NULL);
    } else {
        GtkWidget *text = vbox(0);
        c->box = hbox(11);
        c->name = label_new("", NULL);
        gtk_label_set_ellipsize(GTK_LABEL(c->name), PANGO_ELLIPSIZE_MIDDLE);
        c->details = label_new("", "caption");
        gtk_label_set_ellipsize(GTK_LABEL(c->details), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_size_request(c->icon, 32, 32);
        gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
        gtk_widget_set_hexpand(text, TRUE);
        gtk_widget_add_css_class(c->box, "cell");
        box_add(text, c->name, c->details, NULL);
        box_add(c->box, c->icon, text, NULL);
    }
    gtk_widget_add_css_class(c->details, "numeric");
    g_object_set_data_full(G_OBJECT(c->box), "cell", c, g_free);
    GtkDragSource *drag = drag_source_add(c->box, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    g_signal_connect(drag, "prepare", G_CALLBACK(drag_prepare), c);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(drag_begin), c);
    gtk_list_item_set_child(item, c->box);
}

static void name_bind(GtkSignalListItemFactory *factory, GtkListItem *item,
                      gpointer data)
{
    Cell *c = cell_of(gtk_list_item_get_child(item));
    TfFile *f = gtk_list_item_get_item(item);
    c->file = g_object_ref(f);
    gtk_label_set_text(GTK_LABEL(c->name), f->shown);
    if (c->tile)
        gtk_widget_set_tooltip_text(c->box, f->place && *f->place ? f->place : f->shown);
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_list_item_set_accessible_label(item, f->shown);
#endif
    c->handler = g_signal_connect(f, "changed", G_CALLBACK(cell_show), c);
    tf_file_show(f, c->ex->vault);
    cell_show(f, c);
}

static void name_unbind(GtkSignalListItemFactory *factory, GtkListItem *item,
                        gpointer data)
{
    Cell *c = cell_of(gtk_list_item_get_child(item));
    if (!c->file)
        return;
    g_signal_handler_disconnect(c->file, c->handler);
    tf_file_hide(c->file);
    g_clear_object(&c->file);
}

/* The two columns with nothing but a number. */
static void number_show(TfFile *f, Cell *c)
{
    g_autofree char *text = NULL;
    if (c->tile)                    /* the time */
        text = format_time(f->mtime / 1000000000);
    else if (f->size_known)
        text = format_size(f->size);
    gtk_label_set_text(GTK_LABEL(c->name), text ? text : "");
}

static void number_setup(GtkSignalListItemFactory *factory, GtkListItem *item,
                         gpointer data)
{
    Cell *c = g_new0(Cell, 1);
    c->ex = data;
    c->item = item;
    c->tile = g_object_get_data(G_OBJECT(factory), "time") != NULL;
    c->box = c->name = label_new("", "dim");
    gtk_widget_add_css_class(c->box, "cell");
    gtk_widget_add_css_class(c->box, "numeric");
    gtk_label_set_xalign(GTK_LABEL(c->name), c->tile ? 0 : 1);
    g_object_set_data_full(G_OBJECT(c->box), "cell", c, g_free);
    gtk_list_item_set_child(item, c->box);
}

static void number_bind(GtkSignalListItemFactory *factory, GtkListItem *item,
                        gpointer data)
{
    Cell *c = cell_of(gtk_list_item_get_child(item));
    c->file = g_object_ref(gtk_list_item_get_item(item));
    c->handler = g_signal_connect(c->file, "changed", G_CALLBACK(number_show), c);
    number_show(c->file, c);
}

static void number_unbind(GtkSignalListItemFactory *factory, GtkListItem *item,
                          gpointer data)
{
    Cell *c = cell_of(gtk_list_item_get_child(item));
    if (!c->file)
        return;
    g_signal_handler_disconnect(c->file, c->handler);
    g_clear_object(&c->file);
}

static GtkListItemFactory *factory_new(Explorer *ex, bool name, const char *flag)
{
    GtkListItemFactory *f = gtk_signal_list_item_factory_new();
    if (flag)
        g_object_set_data(G_OBJECT(f), flag, f);
    g_signal_connect(f, "setup", name ? G_CALLBACK(name_setup) : G_CALLBACK(number_setup), ex);
    g_signal_connect(f, "bind", name ? G_CALLBACK(name_bind) : G_CALLBACK(number_bind), ex);
    g_signal_connect(f, "unbind", name ? G_CALLBACK(name_unbind) : G_CALLBACK(number_unbind), ex);
    return f;
}

/* ---- dropping ---------------------------------------------------------------------- */

static void drop_highlight(Explorer *ex, GtkWidget *w)
{
    if (w == ex->drop_cell)
        return;
    if (ex->drop_cell) {
        gtk_widget_remove_css_class(ex->drop_cell, "drop-target");
        gtk_widget_remove_css_class(ex->drop_cell, "dropping");
    }
    g_set_object(&ex->drop_cell, w);
    if (w)
        gtk_widget_add_css_class(w, w == ex->views ? "dropping" : "drop-target");
}

/* Where something dropped here would go. */
static const char *drop_place(Explorer *ex, double x, double y, GtkWidget **w)
{
    GtkWidget *view = gtk_stack_get_visible_child(GTK_STACK(ex->views));
    double vx = x, vy = y;
    graphene_point_t p;
    if (view && gtk_widget_compute_point(ex->views, view,
                                         &GRAPHENE_POINT_INIT((float)x, (float)y), &p))
        vx = p.x, vy = p.y;
    Cell *c = view ? cell_at(view, vx, vy) : NULL;
    if (c && c->file->kind == FILE_FOLDER) {
        GtkWidget *row = c->box;
        /* Highlight the whole row, not just the cell. */
        while (row && !c->tile &&
               strcmp(gtk_widget_get_css_name(row), "row"))
            row = gtk_widget_get_parent(row);
        *w = row ? row : c->box;
        return c->file->path;
    }
    *w = ex->views;
    return folder_query(ex->folder) ? NULL : folder_dir(ex->folder);
}

static GdkDragAction drop_action(Explorer *ex, GtkDropTarget *t, const char *dest)
{
    const GValue *v = gtk_drop_target_get_value(t);
    GdkDrop *drop = gtk_drop_target_get_current_drop(t);
    GdkDragAction offered = drop ? gdk_drop_get_actions(drop) : GDK_ACTION_COPY;
    if (!dest || vault_read_only(ex->vault))
        return 0;
    if (!v || !G_VALUE_HOLDS(v, TF_TYPE_PARCEL))
        return GDK_ACTION_COPY;     /* importing never deletes the original */
    bool move = offered & GDK_ACTION_MOVE;
    return !parcel_fits(g_value_get_boxed(v), ex->tv, dest, &move) ? 0
           : move ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
}

static GdkDragAction drop_motion(GtkDropTarget *t, double x, double y, gpointer data)
{
    Explorer *ex = data;
    GtkWidget *w;
    const char *dest = drop_place(ex, x, y, &w);
    GdkDragAction a = drop_action(ex, t, dest);
    drop_highlight(ex, a ? w : NULL);
    return a;
}

static void drop_leave(GtkDropTarget *t, gpointer data)
{
    drop_highlight(data, NULL);
}

static void take_drop(Explorer *ex, const GValue *value, const char *dest, bool move)
{
    if (G_VALUE_HOLDS(value, TF_TYPE_PARCEL)) {
        parcel_deliver(g_value_get_boxed(value), ex->tv, dest, move, false);
    } else {
        GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
        files_import(ex->tv, files, dest);
        g_slist_free(files);
    }
}

static gboolean dropped(GtkDropTarget *t, const GValue *value, double x, double y,
                        gpointer data)
{
    Explorer *ex = data;
    GtkWidget *w;
    g_autofree char *dest = g_strdup(drop_place(ex, x, y, &w));
    GdkDragAction a = drop_action(ex, t, dest);
    drop_highlight(ex, NULL);
    if (!a)
        return FALSE;
    take_drop(ex, value, dest, a == GDK_ACTION_MOVE);
    return TRUE;
}

static GtkDropTarget *drop_target_new(void)
{
    GType types[] = {TF_TYPE_PARCEL, GDK_TYPE_FILE_LIST};
    GtkDropTarget *t = gtk_drop_target_new(G_TYPE_INVALID,
                                           GDK_ACTION_COPY | GDK_ACTION_MOVE);
    gtk_drop_target_set_gtypes(t, types, 2);
    gtk_drop_target_set_preload(t, TRUE);
    return t;
}

/* ---- the path above the list ----------------------------------------------------------- */

static GdkDragAction crumb_motion(GtkDropTarget *t, double x, double y, gpointer data)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    GdkDragAction a = drop_action(data, t, g_object_get_data(G_OBJECT(w), "path"));
    drop_highlight(data, a ? w : NULL);
    return a;
}

static gboolean crumb_dropped(GtkDropTarget *t, const GValue *value, double x,
                              double y, gpointer data)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    const char *dest = g_object_get_data(G_OBJECT(w), "path");
    GdkDragAction a = drop_action(data, t, dest);
    drop_highlight(data, NULL);
    if (a)
        take_drop(data, value, dest, a == GDK_ACTION_MOVE);
    return a != 0;
}

/* ---- a vault's name in the list of vaults ---- */

static GdkDragAction row_motion(GtkDropTarget *t, double x, double y, gpointer tv)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    Explorer *ex = main_window_explorer(tv);
    const char *dir = ex ? folder_dir(ex->folder) : NULL;
    /* One that is locked can say so. */
    GdkDragAction a = dir ? drop_action(ex, t, dir) : GDK_ACTION_COPY;
    if (a)
        gtk_widget_add_css_class(w, "drop-into");
    else
        gtk_widget_remove_css_class(w, "drop-into");
    return a;
}

static void row_left(GtkDropTarget *t, gpointer tv)
{
    gtk_widget_remove_css_class(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t)),
                                "drop-into");
}

static gboolean row_dropped(GtkDropTarget *t, const GValue *value, double x, double y,
                            gpointer data)
{
    TfVault *tv = data;
    Explorer *ex = main_window_explorer(tv);
    const char *dir = ex ? folder_dir(ex->folder) : NULL;
    row_left(t, tv);
    /* Somebody who takes a vault there wants it in the list, not in another vault. */
    if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
        bool added = vaults_add_files(files);
        g_slist_free(files);
        if (added)
            return TRUE;
    }
    if (!dir) {
        toast("“%s” is locked. Unlock it, then drop the files again.", tv->name);
        return FALSE;
    }
    GdkDragAction a = drop_action(ex, t, dir);
    if (a)
        take_drop(ex, value, dir, a == GDK_ACTION_MOVE);
    return a != 0;
}

void explorer_accept_drops(GtkWidget *w, TfVault *tv)
{
    GtkDropTarget *t = drop_target_new();
    g_signal_connect_object(t, "motion", G_CALLBACK(row_motion), tv, 0);
    g_signal_connect_object(t, "leave", G_CALLBACK(row_left), tv, 0);
    g_signal_connect_object(t, "drop", G_CALLBACK(row_dropped), tv, 0);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(t));
}

static void crumb_clicked(GtkWidget *b, gpointer data)
{
    Explorer *ex = data;
    g_autofree char *dir = g_strdup(g_object_get_data(G_OBJECT(b), "path"));
    g_autofree char *selected = selected_path(ex);
    folder_go_above(ex->folder, dir, selected);
}

static void add_crumb(Explorer *ex, const char *label, const char *path)
{
    GtkWidget *l = gtk_label_new(label), *b = gtk_button_new();
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 28);
    gtk_button_set_child(GTK_BUTTON(b), l);
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    g_object_set_data_full(G_OBJECT(b), "path", g_strdup(path), g_free);
    g_signal_connect(b, "clicked", G_CALLBACK(crumb_clicked), ex);
    GtkDropTarget *t = drop_target_new();
    g_signal_connect(t, "motion", G_CALLBACK(crumb_motion), ex);
    g_signal_connect(t, "leave", G_CALLBACK(drop_leave), ex);
    g_signal_connect(t, "drop", G_CALLBACK(crumb_dropped), ex);
    gtk_widget_add_controller(b, GTK_EVENT_CONTROLLER(t));
    if (!g_str_equal(path, "/")) {
        GtkWidget *sep = icon_new(ICON("forward"), 12);
        gtk_widget_add_css_class(sep, "sep");
        gtk_box_append(GTK_BOX(ex->crumbs), sep);
    }
    gtk_box_append(GTK_BOX(ex->crumbs), b);
}

static void update_crumbs(Explorer *ex)
{
    GtkWidget *w;
    drop_highlight(ex, NULL);
    while ((w = gtk_widget_get_first_child(ex->crumbs)))
        gtk_box_remove(GTK_BOX(ex->crumbs), w);
    add_crumb(ex, ex->tv->name, "/");
    const char *dir = folder_dir(ex->folder);
    for (const char *p = dir + 1; *p;) {
        const char *end = strchrnul(p, '/');
        g_autofree char *raw = g_strndup(p, (gsize)(end - p));
        g_autofree char *name = display_name(raw);
        g_autofree char *path = g_strndup(dir, (gsize)(end - dir));
        add_crumb(ex, name, path);
        p = *end ? end + 1 : end;
    }
    gtk_widget_set_sensitive(ex->back, folder_can_step(ex->folder, -1));
    gtk_widget_set_sensitive(ex->forward, folder_can_step(ex->folder, 1));
}

/* A long path shows its end. */
static void crumbs_resized(GtkAdjustment *a, gpointer data)
{
    gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a));
}

/* ======================================================================== */
/* Changing things                                                           */
/* ======================================================================== */

typedef struct {
    Explorer *ex;
    MakeKind  kind;
    char     *path;                 /* to be renamed, or NULL */
} Naming;

static void named(const char *text, gpointer data)
{
    Naming *n = data;
    if (text && !n->ex->closed && n->path)
        folder_rename(n->ex->folder, n->path, text);
    else if (text && !n->ex->closed)
        folder_make(n->ex->folder, n->kind, text);
    ex_unref(n->ex);
    g_free(n->path);
    g_free(n);
}

/* f: to be renamed, or NULL */
static void ask_name(Explorer *ex, MakeKind kind, TfFile *f)
{
    if (vault_read_only(ex->vault)) {
        toast("The vault is open read-only");
        return;
    }
    if (!f && folder_query(ex->folder))
        return;
    Naming *n = g_new(Naming, 1);
    *n = (Naming){ex_ref(ex), kind, f ? g_strdup(f->path) : NULL};
    const char *initial = f ? f->shown : kind == MAKE_FILE ? "New note.txt" : "";
    prompt_show(ex->page, f ? "Rename" : kind == MAKE_FILE ? "Name of the new text file"
                                                           : "Name of the new folder",
                initial, name_without_ending(initial, f && f->kind == FILE_FOLDER),
                f ? "Rename" : "Create", named, n);
}

static void import_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    Explorer *ex = data;
    bool folders = g_object_get_data(src, "folders") != NULL;
    g_autoptr(GListModel) m =
        folders ? gtk_file_dialog_select_multiple_folders_finish(
                      GTK_FILE_DIALOG(src), res, NULL)
                : gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(src), res,
                                                       NULL);
    GSList *files = NULL;
    for (guint i = m ? g_list_model_get_n_items(m) : 0; i-- > 0;)
        files = g_slist_prepend(files, g_list_model_get_item(m, i));
    if (files)
        file_dialog_led_to(files->data, true);
    if (files && !ex->closed)
        files_import(ex->tv, files, folder_dir(ex->folder));
    else if (files)
        toast("“%s” was locked meanwhile", ex->tv->name);
    g_slist_free_full(files, g_object_unref);
    ex_unref(ex);
}

static void import_dialog(Explorer *ex, bool folders)
{
    if (vault_read_only(ex->vault) || folder_query(ex->folder))
        return;
    GtkFileDialog *d =
        file_dialog_new(folders ? "Import folders into the vault"
                                : "Import files into the vault", "Import");
    if (folders) {
        g_object_set_data(G_OBJECT(d), "folders", d);
        gtk_file_dialog_select_multiple_folders(d, main_window(), NULL,
                                                import_chosen, ex_ref(ex));
    } else {
        gtk_file_dialog_open_multiple(d, main_window(), NULL, import_chosen, ex_ref(ex));
    }
    g_object_unref(d);
}

/* ======================================================================== */
/* Opening                                                                   */
/* ======================================================================== */

/* Not at once: after a double click, the list takes the focus once more. */
static gboolean viewer_focus(gpointer data)
{
    Explorer *ex = data;
    if (!ex->closed && ex->viewer)
        explorer_focus(ex);
    ex_unref(ex);
    return G_SOURCE_REMOVE;
}

static void viewer_shown(Explorer *ex, Viewer *v)
{
    if (!v)
        return;
    explorer_close_viewer(ex);
    ex->viewer = v;
    g_object_ref_sink(v->page);
    gtk_stack_add_named(GTK_STACK(ex->page), v->page, "viewer");
    gtk_stack_set_visible_child(GTK_STACK(ex->page), v->page);
    g_idle_add(viewer_focus, ex_ref(ex));
}

typedef struct {
    Explorer *ex;
    TfFile   *file;
} Unknown;

static void unknown_answered(int response, unsigned checked, gpointer data)
{
    Unknown *u = data;
    if (!u->ex->closed && response == 1)
        ex_open(u->ex, u->file, FILE_TEXT);
    else if (!u->ex->closed && response == 2)
        vault_open_file(u->ex->tv, u->file->path);
    g_object_unref(u->file);
    ex_unref(u->ex);
    g_free(u);
}

/* No viewer, or none that would work here. */
static void open_elsewhere(Explorer *ex, TfFile *f, const char *why)
{
    bool other = settings.allow_open_with;
    Unknown *u = g_new(Unknown, 1);
    *u = (Unknown){ex_ref(ex), g_object_ref(f)};
    g_autofree char *title = g_strdup_printf("“%s” cannot be shown here", f->shown);
    Question q = {.title = title, .body = why,
                  .labels = {"Cancel", "Show as text", other ? "Other program…" : NULL},
                  .about = ex->vault};
    front_ask(&q, unknown_answered, u);
}

static void ex_open(Explorer *ex, TfFile *f, FileKind as)
{
    const char *why;
    g_autoptr(TfFile) target = NULL;
    switch (tf_file_open_as(f, ex->vault, as, &why)) {
    case FILE_FOLDER:
        go(ex, f->path);
        break;
    case FILE_LINK:
        if ((target = tf_file_follow(f, ex->vault)))
            ex_open(ex, target, target->kind);
        break;
    case FILE_IMAGE:
        viewer_shown(ex, image_viewer_new(ex, f->path));
        break;
    case FILE_TEXT:
        viewer_shown(ex, text_viewer_new(ex, f->path));
        break;
    case FILE_VIDEO:
        viewer_shown(ex, media_viewer_new(ex, f->path, true));
        break;
    case FILE_AUDIO:
        viewer_shown(ex, media_viewer_new(ex, f->path, false));
        break;
    case FILE_PDF:
        viewer_shown(ex, pdf_viewer_new(ex, f->path));
        break;
    default:
        open_elsewhere(ex, f, why);
    }
}

/* ---- viewers coming and going ------------------------------------------------------ */

void viewer_base_init(Viewer *v, Explorer *ex, const char *path)
{
    v->refs = 1;
    v->ex = ex;
    v->vault = vault_ref(ex->vault);
    v->path = g_strdup(path);
}

Viewer *viewer_ref(Viewer *v)
{
    v->refs++;
    return v;
}

void viewer_unref(Viewer *v)
{
    if (--v->refs)
        return;
    GtkWidget *page = v->page;
    Vault *vault = v->vault;
    char *path = v->path;
    v->free(v);
    g_object_unref(page);
    vault_unref(vault);
    g_free(path);
}

static gboolean viewer_page_gone(gpointer data)
{
    Viewer *v = data;
    GtkWidget *stack = gtk_widget_get_parent(v->page);
    if (stack)
        gtk_stack_remove(GTK_STACK(stack), v->page);
    viewer_unref(v);
    return G_SOURCE_REMOVE;
}

void explorer_close_viewer(Explorer *ex)
{
    Viewer *v = g_steal_pointer(&ex->viewer);
    if (!v)
        return;
    v->gone = true;
    dialogs_dismiss(v->page);
    something_to_lose();
    if (v->stop)
        v->stop(v);
    if (ex->closed) {
        viewer_unref(v);
        return;
    }
    main_window_fullscreen(false);
    static guint n;
    g_autofree char *name = g_strdup_printf("old %u", ++n);
    gtk_stack_page_set_name(gtk_stack_get_page(GTK_STACK(ex->page), v->page), name);
    /* At once: there would be nothing to fade from, as the viewer goes right away. */
    gtk_stack_set_visible_child_full(GTK_STACK(ex->page), "files",
                                     GTK_STACK_TRANSITION_TYPE_NONE);
    /* Not now: this is mostly called by something in the viewer. */
    g_idle_add(viewer_page_gone, v);
}

void viewer_leave(Viewer *v)
{
    Explorer *ex = v->ex;
    if (v->gone)
        return;
    g_autofree char *path = g_strdup(v->path);
    explorer_close_viewer(ex);
    select_path(ex, path, true);
}

/* ======================================================================== */
/* Actions and menus                                                         */
/* ======================================================================== */

static void set_grid(Explorer *ex, bool grid)
{
    g_autoptr(TfFile) f = only_selected(ex);
    settings.grid = grid;
    settings_save();
    gtk_image_set_from_icon_name(GTK_IMAGE(ex->view_icon),
                                 grid ? ICON("list") : ICON("grid"));
    folder_changed(ex);
    if (f)
        select_path(ex, f->path, true);
}

static void show_in_folder(Explorer *ex, TfFile *f)
{
    g_autofree char *dir = vault_path_parent(f->path);
    folder_show(ex->folder, dir, f->path);
}

/* The folder something is pasted into: a selected one only from its menu. */
static void explorer_action(GSimpleAction *action, GVariant *param, gpointer data)
{
    Explorer *ex = data;
    const char *a = g_action_get_name(G_ACTION(action));
    const char *arg = param ? g_variant_get_string(param, NULL) : NULL;
    g_autoptr(TfFile) one = only_selected(ex);
    if (!folder_dir(ex->folder))
        return;
#define IS(name) g_str_equal(a, name)
    if (IS("back"))
        go_history(ex, -1);
    else if (IS("forward"))
        go_history(ex, 1);
    else if (IS("up"))
        folder_up(ex->folder);
    else if (IS("refresh"))
        folder_refresh(ex->folder);
    else if (IS("open") && one)
        ex_open(ex, one, one->kind);
    else if (IS("open-as") && one)
        ex_open(ex, one, (FileKind)atoi(arg));
    else if (IS("open-with") && one)
        vault_open_file(ex->tv, one->path);
    else if (IS("cut"))
        to_clipboard(ex, true);
    else if (IS("copy"))
        to_clipboard(ex, false);
    else if (IS("paste"))
        paste(ex, folder_dir(ex->folder));
    else if (IS("paste-into") && one)
        paste(ex, one->path);
    else if (IS("rename") && one)
        ask_name(ex, MAKE_FILE, one);
    else if (IS("delete") || IS("export") || IS("convert") || IS("convert-back")) {
        g_autoptr(GPtrArray) files = selected_files(ex);
        if (IS("delete"))
            files_delete(ex->tv, files);
        else if (IS("export"))
            files_export(ex->tv, files);
        else
            files_convert(ex->tv, files, IS("convert-back"));
    }
    else if (IS("show-in-folder") && one)
        show_in_folder(ex, one);
    else if (IS("new-folder"))
        ask_name(ex, MAKE_FOLDER, NULL);
    else if (IS("new-file"))
        ask_name(ex, MAKE_FILE, NULL);
    else if (IS("import-files"))
        import_dialog(ex, false);
    else if (IS("import-folders"))
        import_dialog(ex, true);
    else if (IS("select-all"))
        gtk_selection_model_select_all(ex->selection);
    else if (IS("find")) {
        if (gtk_widget_get_visible(ex->searchbar))
            search_close(ex);
        else
            search_open(ex);
    } else if (IS("toggle-view"))
        set_grid(ex, !settings.grid);
    else if (IS("sort")) {
        settings.sort_key = atoi(arg);
        settings_save();
        apply_sort(ex);
        update_checks(ex);
    }
#undef IS
}

/* Check items in the menus. */
static const struct {
    const char *name;
    bool       *value;
} toggles[] = {{"descending", &settings.sort_descending},
               {"folders-first", &settings.folders_first},
               {"show-thumbnails", &settings.thumbnails},
               {"show-details", &settings.details},
               {"show-folder-sizes", &settings.folder_sizes}};

/* What the menus have a mark at. It can also be changed elsewhere: by clicking on the
 * head of a column, or in the settings. */
static void update_checks(Explorer *ex)
{
    g_autofree char *key = g_strdup_printf("%d", settings.sort_key);
    if (!ex->actions)
        return;
    GActionMap *map = G_ACTION_MAP(ex->actions);
    g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(map, "sort")),
                              g_variant_new_string(key));
    for (guint i = 0; i < G_N_ELEMENTS(toggles); i++)
        g_simple_action_set_state(
            G_SIMPLE_ACTION(g_action_map_lookup_action(map, toggles[i].name)),
            g_variant_new_boolean(*toggles[i].value));
}

static void toggled(GSimpleAction *action, GVariant *param, gpointer data)
{
    Explorer *ex = data;
    for (guint i = 0; i < G_N_ELEMENTS(toggles); i++) {
        if (!g_str_equal(toggles[i].name, g_action_get_name(G_ACTION(action))))
            continue;
        *toggles[i].value = !*toggles[i].value;
        g_simple_action_set_state(action, g_variant_new_boolean(*toggles[i].value));
        if (i == 0)
            apply_sort(ex);
        else
            explorer_settings_changed(ex);
    }
    settings_save();
}

static void add_explorer_actions(Explorer *ex)
{
    static const char *const names[] = {
        "back", "forward", "up", "refresh", "open", "open-with", "cut", "copy",
        "paste", "paste-into", "rename", "delete", "export", "convert", "convert-back",
        "show-in-folder",
        "new-folder", "new-file", "import-files", "import-folders",
        "select-all", "find", "toggle-view", "open-as", "sort"};
    g_autoptr(GSimpleActionGroup) group = g_simple_action_group_new();
    for (guint i = 0; i < G_N_ELEMENTS(names) + G_N_ELEMENTS(toggles); i++) {
        g_autoptr(GSimpleAction) a = NULL;
        if (i >= G_N_ELEMENTS(names)) {
            guint k = i - G_N_ELEMENTS(names);
            a = g_simple_action_new_stateful(toggles[k].name, NULL,
                                             g_variant_new_boolean(*toggles[k].value));
            g_signal_connect(a, "activate", G_CALLBACK(toggled), ex);
        } else {
            if (g_str_equal(names[i], "sort")) {
                g_autofree char *now = g_strdup_printf("%d", settings.sort_key);
                a = g_simple_action_new_stateful(names[i], G_VARIANT_TYPE_STRING,
                                                 g_variant_new_string(now));
            } else {
                a = g_simple_action_new(names[i], g_str_equal(names[i], "open-as")
                                                      ? G_VARIANT_TYPE_STRING : NULL);
            }
            g_signal_connect(a, "activate", G_CALLBACK(explorer_action), ex);
        }
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(a));
    }
    gtk_widget_insert_action_group(ex->page, "e", G_ACTION_GROUP(group));
    ex->actions = group;
}

static void menu_add(GMenu *m, const char *label, const char *action,
                     const char *accel)
{
    GMenuItem *i = g_menu_item_new(label, action);
    if (accel)
        g_menu_item_set_attribute(i, "accel", "s", accel);
    g_menu_append_item(m, i);
    g_object_unref(i);
}

static void menu_section(GMenu *m, GMenu *section)
{
    if (g_menu_model_get_n_items(G_MENU_MODEL(section)))
        g_menu_append_section(m, NULL, G_MENU_MODEL(section));
    g_object_unref(section);
}

static GMenu *add_menu(void)
{
    GMenu *m = g_menu_new(), *a = g_menu_new(), *b = g_menu_new();
    menu_add(a, "New folder…", "e.new-folder", "<Control><Shift>n");
    menu_add(a, "New text file…", "e.new-file", NULL);
    menu_add(b, "Import files…", "e.import-files", "<Control>i");
    menu_add(b, "Import folders…", "e.import-folders", NULL);
    menu_section(m, a);
    menu_section(m, b);
    return m;
}

static GMenu *sort_menu(void)
{
    GMenu *m = g_menu_new(), *a = g_menu_new(), *b = g_menu_new();
    menu_add(a, "Name", "e.sort::0", NULL);
    menu_add(a, "Size", "e.sort::1", NULL);
    menu_add(a, "Time of change", "e.sort::2", NULL);
    menu_add(b, "Reversed", "e.descending", NULL);
    menu_add(b, "Folders first", "e.folders-first", NULL);
    menu_section(m, a);
    menu_section(m, b);
    return m;
}

static GMenu *show_menu(void)
{
    GMenu *m = g_menu_new();
    menu_add(m, "Previews of pictures and videos", "e.show-thumbnails", NULL);
    menu_add(m, "Size and items below the name", "e.show-details", NULL);
    menu_add(m, "Sizes of folders", "e.show-folder-sizes", NULL);
    return m;
}

static void add_view_menus(GMenu *m)
{
    GMenu *sort = sort_menu(), *show = show_menu();
    g_menu_append_submenu(m, "Sort by", G_MENU_MODEL(sort));
    g_menu_append_submenu(m, "Show", G_MENU_MODEL(show));
    g_object_unref(sort);
    g_object_unref(show);
}

static GMenuModel *context_menu(Explorer *ex)
{
    g_autoptr(GPtrArray) files = selected_files(ex);
    GMenu *m = g_menu_new(), *a = g_menu_new(), *b = g_menu_new(), *c = g_menu_new();
    bool change = !vault_read_only(ex->vault);
    TfFile *one = files->len == 1 ? files->pdata[0] : NULL;
    if (files->len) {
        if (one)
            menu_add(a, "Open", "e.open", "Return");
        if (one && S_ISREG(one->mode)) {
            GMenu *as = g_menu_new();
            for (int k = FILE_IMAGE; k <= FILE_PDF; k++) {
                static const char *const names[] = {
                    [FILE_IMAGE] = "Image", [FILE_VIDEO] = "Video",
                    [FILE_AUDIO] = "Audio", [FILE_TEXT] = "Text",
                    [FILE_PDF] = "PDF"};
                g_autofree char *action = g_strdup_printf("e.open-as::%d", k);
                g_menu_append(as, names[k], action);
            }
            g_menu_append_submenu(a, "Open as", G_MENU_MODEL(as));
            g_object_unref(as);
            if (settings.allow_open_with)
                menu_add(a, "Open with other program…", "e.open-with", NULL);
        }
        if (one && folder_query(ex->folder))
            menu_add(a, "Show in its folder", "e.show-in-folder", NULL);
        if (change)
            menu_add(b, "Cut", "e.cut", "<Control>x");
        menu_add(b, "Copy", "e.copy", "<Control>c");
        if (one && one->kind == FILE_FOLDER && can_paste(ex) && !folder_query(ex->folder))
            menu_add(b, "Paste into folder", "e.paste-into", NULL);
        const char *convert = files_can_convert(ex->tv, files, false);
        const char *back = files_can_convert(ex->tv, files, true);
        if (convert)
            menu_add(c, convert, "e.convert", NULL);
        if (back)
            menu_add(c, back, "e.convert-back", NULL);
        if (settings.allow_export)
            menu_add(c, "Export…", "e.export", "<Control>e");
        if (change && one)
            menu_add(c, "Rename…", "e.rename", "F2");
        if (change)
            menu_add(c, "Delete…", "e.delete", "Delete");
    } else {
        if (change && !folder_query(ex->folder)) {
            GMenu *add = add_menu();
            menu_section(m, add);
            if (can_paste(ex))
                menu_add(a, "Paste", "e.paste", "<Control>v");
        }
        menu_add(a, "Select all", "e.select-all", "<Control>a");
        add_view_menus(b);
        menu_add(b, "Refresh", "e.refresh", "F5");
    }
    menu_section(m, a);
    menu_section(m, b);
    menu_section(m, c);
    return G_MENU_MODEL(m);
}

static GMenuModel *more_menu(gpointer data)
{
    Explorer *ex = data;
    GMenu *m = g_menu_new(), *a = g_menu_new();
    add_view_menus(a);
    menu_add(a, "Select all", "e.select-all", "<Control>a");
    menu_add(a, "Refresh", "e.refresh", "F5");
    menu_section(m, a);
    GMenuModel *v = vault_menu(ex->tv);
    for (int i = 0; i < g_menu_model_get_n_items(v); i++) {
        GMenuItem *item = g_menu_item_new_from_model(v, i);
        g_menu_append_item(m, item);
        g_object_unref(item);
    }
    g_object_unref(v);
    return G_MENU_MODEL(m);
}

/* The keyboard goes back to the files, or it would be left with something far away. */
static gboolean popover_gone(gpointer data)
{
    GtkWidget *pop = data;
    Explorer *ex = g_object_get_data(G_OBJECT(pop), "explorer");
    GtkWidget *focus = gtk_window_get_focus(main_window());
    gtk_widget_unparent(pop);
    if (!ex->closed && !ex->viewer && gtk_widget_get_mapped(ex->page) &&
        (!focus || !gtk_widget_is_ancestor(focus, ex->files) || GTK_IS_POPOVER(focus)))
        explorer_focus(ex);
    ex_unref(ex);
    return G_SOURCE_REMOVE;
}

static void popover_closed(GtkWidget *pop, gpointer data)
{
    /* Not right away: the chosen action has yet to run. */
    g_idle_add(popover_gone, pop);
}

static void popup_at(Explorer *ex, GtkWidget *w, double x, double y)
{
    g_autoptr(GMenuModel) menu = context_menu(ex);
    GtkWidget *pop = gtk_popover_menu_new_from_model(menu);
    graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y);
    if (w != ex->files)
        (void)!gtk_widget_compute_point(w, ex->files, &p, &p);
    gtk_widget_set_parent(pop, ex->files);
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_widget_set_halign(pop, GTK_ALIGN_START);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop),
                                &(GdkRectangle){(int)p.x, (int)p.y, 1, 1});
    g_object_set_data(G_OBJECT(pop), "explorer", ex_ref(ex));
    g_signal_connect(pop, "closed", G_CALLBACK(popover_closed), NULL);
    gtk_popover_popup(GTK_POPOVER(pop));
}

static void menu_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    Explorer *ex = data;
    GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    Cell *c = cell_at(view, x, y);
    if (!folder_dir(ex->folder))
        return;
    if (c) {
        guint pos = gtk_list_item_get_position(c->item);
        if (!gtk_selection_model_is_selected(ex->selection, pos))
            gtk_selection_model_select_item(ex->selection, pos, TRUE);
    } else {
        gtk_selection_model_unselect_all(ex->selection);
    }
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    popup_at(ex, view, x, y);
}

/* Dragging moves files or selects with a rectangle, depending on where it begins.
 * GTK would do both at once. */
static void before_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    Explorer *ex = data;
    GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    Cell *c = cell_at(view, x, y);
    graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y);
    bool take = c && c->icon && gtk_widget_compute_point(view, c->box, &p, &p) &&
                on_contents(c, p.x);
    if (view == ex->grid)
        gtk_grid_view_set_enable_rubberband(GTK_GRID_VIEW(view), !take);
    else
        gtk_column_view_set_enable_rubberband(GTK_COLUMN_VIEW(view), !take);
}

/* Clicking beside the files deselects them. */
static void empty_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    GtkWidget *view = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    if (!cell_at(view, x, y) &&
        !(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g)) &
          (GDK_SHIFT_MASK | GDK_CONTROL_MASK)))
        gtk_selection_model_unselect_all(((Explorer *)data)->selection);
}

/* Mouse buttons for "back" and "forward". */
static void side_click(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    guint b = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
    if (b == 8 || b == 9)
        go_history(data, b == 8 ? -1 : 1);
}

static void activated(GtkWidget *view, guint pos, gpointer data)
{
    Explorer *ex = data;
    g_autoptr(TfFile) f = g_list_model_get_item(G_LIST_MODEL(ex->selection), pos);
    if (f)
        ex_open(ex, f, f->kind);
}

bool explorer_key(Explorer *ex, guint key, GdkModifierType state, bool early)
{
    static const struct {
        guint           key;
        GdkModifierType mods;
        const char     *action;
    } keys[] = {
        {GDK_KEY_BackSpace, 0, "up"}, {GDK_KEY_Up, GDK_ALT_MASK, "up"},
        {GDK_KEY_Left, GDK_ALT_MASK, "back"}, {GDK_KEY_Back, 0, "back"},
        {GDK_KEY_Right, GDK_ALT_MASK, "forward"}, {GDK_KEY_Forward, 0, "forward"},
        {GDK_KEY_F2, 0, "rename"}, {GDK_KEY_F5, 0, "refresh"},
        {GDK_KEY_r, GDK_CONTROL_MASK, "refresh"},
        {GDK_KEY_Delete, 0, "delete"}, {GDK_KEY_KP_Delete, 0, "delete"},
        {GDK_KEY_x, GDK_CONTROL_MASK, "cut"}, {GDK_KEY_c, GDK_CONTROL_MASK, "copy"},
        {GDK_KEY_v, GDK_CONTROL_MASK, "paste"},
        {GDK_KEY_a, GDK_CONTROL_MASK, "select-all"},
        {GDK_KEY_f, GDK_CONTROL_MASK, "find"},
        {GDK_KEY_e, GDK_CONTROL_MASK, "export"},
        {GDK_KEY_i, GDK_CONTROL_MASK, "import-files"},
        {GDK_KEY_n, GDK_CONTROL_MASK | GDK_SHIFT_MASK, "new-folder"},
    };
    Viewer *v = ex->viewer;
    state &= GDK_SHIFT_MASK | GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK;
    key = gdk_keyval_to_lower(key);
    /* "+" may take Shift on one keyboard and not on another. */
    gunichar typed = gdk_keyval_to_unicode(key);
    if (typed > ' ' && !g_unichar_isalpha(typed))
        state &= ~GDK_SHIFT_MASK;
    if (v) {
        if (v->key && v->early_keys == early && v->key(v, key, state))
            return true;
        if (!early && key == GDK_KEY_F11 && !state) {
            main_window_toggle_fullscreen();
            return true;
        }
        if (!early && key == GDK_KEY_Escape) {
            if (main_window_is_fullscreen())
                main_window_end_fullscreen();
            else if (v->close)
                v->close(v);
            else
                viewer_leave(v);
            return true;
        }
        return false;
    }
    if (early)
        return false;
    if (key == GDK_KEY_F11 && !state) {
        main_window_toggle_fullscreen();
        return true;
    }
    if (key == GDK_KEY_Escape && !state) {
        if (gtk_widget_get_visible(ex->searchbar))
            search_close(ex);
        else
            gtk_selection_model_unselect_all(ex->selection);
        return true;
    }
    if (key == GDK_KEY_Menu || (key == GDK_KEY_F10 && state == GDK_SHIFT_MASK)) {
        popup_at(ex, ex->files, 60, 110);
        return true;
    }
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++)
        if (key == keys[i].key && state == keys[i].mods) {
            g_autofree char *name = g_strconcat("e.", keys[i].action, NULL);
            gtk_widget_activate_action(ex->page, name, NULL);
            return true;
        }
    return false;
}

/* ======================================================================== */
/* Banners and the status bar                                                */
/* ======================================================================== */

static void update_status(Explorer *ex)
{
    g_autoptr(GPtrArray) files = selected_files(ex);
    g_autofree char *text = folder_status(ex->folder, files);
    gtk_label_set_text(GTK_LABEL(ex->status), text);
}

static void selection_changed(GtkSelectionModel *m, guint pos, guint n, gpointer data)
{
    update_status(data);
}

static GtkWidget *banner_new(const char *icon, const char *text, bool info)
{
    GtkWidget *b = hbox(10), *l = wrapped_label(text, NULL);
    gtk_widget_add_css_class(b, "banner");
    if (info)
        gtk_widget_add_css_class(b, "info");
    gtk_widget_set_hexpand(l, TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), -1);
    box_add(b, icon_new(icon, 16), l, NULL);
    return b;
}

static void update_banners(TfVault *tv, gpointer page)
{
    Explorer *ex = explorer_of(page);
    GtkWidget *w;
    if (!ex || ex->closed)
        return;
    while ((w = gtk_widget_get_first_child(ex->banners)))
        gtk_box_remove(GTK_BOX(ex->banners), w);
    g_autoptr(GPtrArray) notes = vault_notes(tv);
    for (guint i = 0; i < notes->len; i++) {
        const VaultNote *n = notes->pdata[i];
        const bool good = n->kind == NOTE_MOUNTED;
        w = banner_new(good ? ICON("mount") : ICON("warning"), n->text, good);
        for (guint k = 0; k < G_N_ELEMENTS(n->actions) && n->actions[k]; k++) {
            bool main = g_str_equal(n->actions[k], "repair");
            g_autofree char *action = g_strconcat("v.", n->actions[k], NULL);
            GtkWidget *b = text_button(n->labels[k], main ? "suggested" : NULL);
            gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
            gtk_box_append(GTK_BOX(w), b);
        }
        gtk_box_append(GTK_BOX(ex->banners), w);
    }
    gtk_widget_set_visible(ex->mount, settings.allow_mount);
    gtk_widget_set_tooltip_text(ex->mount, tv->mount ? "Open the mounted folder"
                                                     : "Mount as a folder");
    if ((w = gtk_widget_get_first_child(ex->crumbs)))
        gtk_label_set_text(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(w))), tv->name);
}

/* ======================================================================== */
/* Putting it together                                                       */
/* ======================================================================== */

static GtkWidget *scrolled(GtkWidget *child)
{
    GtkWidget *s = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), child);
    gtk_widget_set_vexpand(s, TRUE);
    return s;
}

static void add_clicks(Explorer *ex, GtkWidget *view)
{
    GtkGesture *menu = gtk_gesture_click_new(), *empty = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(menu), GDK_BUTTON_SECONDARY);
    g_signal_connect(menu, "pressed", G_CALLBACK(menu_click), ex);
    gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(menu));
    g_signal_connect(empty, "pressed", G_CALLBACK(empty_click), ex);
    gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(empty));
    if (view == ex->list || view == ex->grid) {
        GtkGesture *before = gtk_gesture_click_new();
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(before),
                                                   GTK_PHASE_CAPTURE);
        g_signal_connect(before, "pressed", G_CALLBACK(before_click), ex);
        gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(before));
    }
}

static void add_views(Explorer *ex)
{
    static const struct {
        const char *title;
        int width;
    } columns[] = {[SORT_NAME] = {"Name", 0}, [SORT_SIZE] = {"Size", 104},
                   [SORT_DATE] = {"Changed", 172}};
    ex->list = gtk_column_view_new(NULL);
    for (int i = 0; i < 3; i++) {
        GtkListItemFactory *f = factory_new(ex, i == 0, i == 2 ? "time" : NULL);
        GtkSorter *s = GTK_SORTER(gtk_custom_sorter_new(by_key, GINT_TO_POINTER(i), NULL));
        ex->columns[i] = gtk_column_view_column_new(columns[i].title, f);
        gtk_column_view_column_set_sorter(ex->columns[i], s);
        gtk_column_view_column_set_expand(ex->columns[i], i == 0);
        gtk_column_view_column_set_resizable(ex->columns[i], TRUE);
        if (columns[i].width)
            gtk_column_view_column_set_fixed_width(ex->columns[i],
                                                   scaled(columns[i].width));
        gtk_column_view_append_column(GTK_COLUMN_VIEW(ex->list), ex->columns[i]);
        g_object_unref(ex->columns[i]);     /* the view keeps it */
        g_object_unref(s);
    }
    ex->folders_first = gtk_custom_sorter_new(by_folder, NULL, NULL);
    GtkSorter *by_column = gtk_column_view_get_sorter(GTK_COLUMN_VIEW(ex->list));
    GtkMultiSorter *all = gtk_multi_sorter_new();
    gtk_multi_sorter_append(all, GTK_SORTER(g_object_ref(ex->folders_first)));
    gtk_multi_sorter_append(all, g_object_ref(by_column));
    GtkSortListModel *sorted = gtk_sort_list_model_new(
        g_object_ref(folder_files(ex->folder)), GTK_SORTER(all));
    ex->selection = GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(sorted)));
    g_signal_connect(ex->selection, "selection-changed",
                     G_CALLBACK(selection_changed), ex);
    gtk_column_view_set_model(GTK_COLUMN_VIEW(ex->list), ex->selection);
    gtk_column_view_set_enable_rubberband(GTK_COLUMN_VIEW(ex->list), TRUE);
    gtk_column_view_set_show_row_separators(GTK_COLUMN_VIEW(ex->list), FALSE);
    apply_sort(ex);
    g_signal_connect(by_column, "changed", G_CALLBACK(sort_changed), ex);

    ex->grid = gtk_grid_view_new(g_object_ref(ex->selection),
                                 factory_new(ex, true, "tile"));
    gtk_grid_view_set_max_columns(GTK_GRID_VIEW(ex->grid), 24);
    gtk_grid_view_set_enable_rubberband(GTK_GRID_VIEW(ex->grid), TRUE);

    GtkWidget *note = vbox(8), *spinner = gtk_spinner_new();
    ex->note_icon = icon_new(ICON("folder"), 64);
    gtk_widget_add_css_class(ex->note_icon, "dim");
    ex->note_title = gtk_label_new(NULL);
    gtk_widget_add_css_class(ex->note_title, "title-2");
    ex->note_text = wrapped_label("", "dim");
    gtk_label_set_justify(GTK_LABEL(ex->note_text), GTK_JUSTIFY_CENTER);
    gtk_label_set_xalign(GTK_LABEL(ex->note_text), 0.5);
    box_add(note, ex->note_icon, ex->note_title, ex->note_text, NULL);
    gtk_widget_set_valign(note, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(note, 60);
    GtkWidget *note_area = vbox(0);
    gtk_widget_set_vexpand(note, TRUE);
    gtk_box_append(GTK_BOX(note_area), note);
    gtk_spinner_start(GTK_SPINNER(spinner));
    gtk_widget_set_size_request(spinner, 32, 32);
    gtk_widget_set_halign(spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(spinner, GTK_ALIGN_CENTER);

    ex->views = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(ex->views), spinner, "loading");
    gtk_stack_add_named(GTK_STACK(ex->views), scrolled(ex->list), "list");
    gtk_stack_add_named(GTK_STACK(ex->views), scrolled(ex->grid), "grid");
    gtk_stack_add_named(GTK_STACK(ex->views), note_area, "note");
    gtk_widget_set_vexpand(ex->views, TRUE);
    add_clicks(ex, ex->list);
    add_clicks(ex, ex->grid);
    add_clicks(ex, note_area);
    g_signal_connect(ex->list, "activate", G_CALLBACK(activated), ex);
    g_signal_connect(ex->grid, "activate", G_CALLBACK(activated), ex);

    GtkDropTarget *t = drop_target_new();
    g_signal_connect(t, "motion", G_CALLBACK(drop_motion), ex);
    g_signal_connect(t, "leave", G_CALLBACK(drop_leave), ex);
    g_signal_connect(t, "drop", G_CALLBACK(dropped), ex);
    gtk_widget_add_controller(ex->views, GTK_EVENT_CONTROLLER(t));
}

static GtkWidget *explorer_header(Explorer *ex)
{
    GtkWidget *first = hbox(2), *scroll = gtk_scrolled_window_new(), *end;
    ex->back = icon_button(ICON("back"), "Back", "e.back");
    ex->forward = icon_button(ICON("forward"), "Forward", "e.forward");
    GtkWidget *vaults_button = list_button();
    main_window_stand_in(vaults_button, false);
    box_add(first, vaults_button, ex->back, ex->forward, NULL);
    ex->crumbs = hbox(0);
    gtk_widget_add_css_class(ex->crumbs, "pathbar");
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), ex->crumbs);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
    g_signal_connect(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroll)),
                     "changed", G_CALLBACK(crumbs_resized), NULL);
    GtkWidget *bar = toolbar_new(first, scroll, &end);

    GtkWidget *view = icon_button(ICON("grid"), "Change the view", "e.toggle-view");
    ex->view_icon = gtk_button_get_child(GTK_BUTTON(view));
    gtk_image_set_from_icon_name(GTK_IMAGE(ex->view_icon),
                                 settings.grid ? ICON("list") : ICON("grid"));
    ex->mount = icon_button(ICON("mount"), "Mount as a folder", "v.open-folder");
    g_autoptr(GMenu) add = add_menu();
    GtkWidget *plus = menu_button(ICON("add"), "Add files", G_MENU_MODEL(add));
    gtk_widget_set_visible(plus, !vault_read_only(ex->vault));
    /* These are in the menu too, and the folder's name matters more. */
    GtkWidget *extra = hbox(2);
    box_add(extra, view, ex->mount, NULL);
    main_window_if_roomy(extra);
    main_window_if_roomy(ex->forward);
    gtk_widget_set_size_request(scroll, 80, -1);
    box_add(end, plus, icon_button(ICON("search"), "Search", "e.find"), extra,
            live_menu_button(ICON("menu"), "More", more_menu, ex),
            icon_button(ICON("lock"), "Lock the vault", "v.lock"), NULL);
    return bar;
}

static GtkWidget *explorer_searchbar(Explorer *ex)
{
    GtkWidget *b = hbox(8);
    ex->entry = gtk_search_entry_new();
    g_object_set(ex->entry, "placeholder-text", "Search this folder and below", NULL);
    name_widget(ex->entry, "Search this folder and below");
    gtk_widget_set_hexpand(ex->entry, TRUE);
    ex->regex = gtk_toggle_button_new_with_label(".*");
    gtk_widget_add_css_class(ex->regex, "flat");
    gtk_widget_add_css_class(ex->regex, "mono");
    gtk_widget_set_tooltip_text(ex->regex, "Regular expression");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ex->regex), settings.search_regex);
    g_signal_connect(ex->regex, "toggled", G_CALLBACK(regex_toggled), ex);
    g_signal_connect(ex->entry, "changed", G_CALLBACK(search_typed), ex);
    g_signal_connect(ex->entry, "activate", G_CALLBACK(search_entered), ex);
    g_signal_connect_swapped(ex->entry, "stop-search", G_CALLBACK(search_close), ex);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(search_key), ex);
    gtk_widget_add_controller(ex->entry, keys);
    gtk_widget_add_css_class(b, "searchbar");
    box_add(b, ex->entry, ex->regex, icon_button(ICON("close"), "Close", "e.find"),
            NULL);
    gtk_widget_set_visible(b, FALSE);
    return b;
}

static void explorer_destroyed(GtkWidget *page, gpointer data)
{
    Explorer *ex = data;
    if (ex->closed)
        return;
    ex->closed = true;
    explorer_close_viewer(ex);
    dialogs_dismiss(ex->page);
    g_clear_handle_id(&ex->search_timer, g_source_remove);
    g_clear_object(&ex->drop_cell);
    g_signal_handlers_disconnect_by_data(ex->selection, ex);
    g_signal_handlers_disconnect_by_data(
        gdk_display_get_clipboard(gdk_display_get_default()), ex);
    g_clear_pointer(&ex->folder, folder_free);
    ex_unref(ex);
}

GtkWidget *explorer_new(TfVault *tv)
{
    static const FolderFuncs funcs = {folder_changed, folder_arrived, folder_reorder,
                                      folder_made, folder_found, folder_seen};
    Explorer *ex = g_new0(Explorer, 1);
    ex->refs = 1;
    ex->tv = g_object_ref(tv);
    ex->vault = vault_ref(tv->vault);
    ex->folder = folder_new(tv, &funcs, ex);
    ex->page = gtk_stack_new();
    ex->files = vbox(0);
    gtk_stack_set_transition_type(GTK_STACK(ex->page),
                                  GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(ex->page), 120);
    g_object_set_data(G_OBJECT(ex->page), "explorer", ex);
    add_explorer_actions(ex);
    add_views(ex);

    GtkWidget *bar = hbox(10);
    ex->status = label_new("", "caption");
    gtk_widget_set_hexpand(ex->status, TRUE);
    ex->space = label_new("", "caption");
    gtk_widget_add_css_class(ex->status, "numeric");
    gtk_widget_add_css_class(ex->space, "numeric");
    gtk_widget_add_css_class(bar, "statusbar");
    gtk_box_append(GTK_BOX(bar), ex->status);
    if (vault_read_only(ex->vault)) {
        GtkWidget *chip = gtk_label_new("read-only");
        gtk_widget_add_css_class(chip, "chip");
        gtk_widget_add_css_class(chip, "warn");
        gtk_box_append(GTK_BOX(bar), chip);
    }
    gtk_box_append(GTK_BOX(bar), ex->space);

    ex->banners = vbox(0);
    GtkWidget *header = explorer_header(ex);
    ex->searchbar = explorer_searchbar(ex);
    box_add(ex->files, header, ex->searchbar, ex->banners, ex->views, bar, NULL);
    gtk_stack_add_named(GTK_STACK(ex->page), ex->files, "files");
    /* Typing in the list searches. */
    gtk_search_entry_set_key_capture_widget(GTK_SEARCH_ENTRY(ex->entry), ex->views);

    GtkGesture *side = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(side), 0);
    g_signal_connect(side, "pressed", G_CALLBACK(side_click), ex);
    gtk_widget_add_controller(ex->files, GTK_EVENT_CONTROLLER(side));
    g_signal_connect(ex->page, "destroy", G_CALLBACK(explorer_destroyed), ex);
    g_signal_connect(ex->page, "map", G_CALLBACK(look_again), ex);
    g_signal_connect_object(tv, "changed", G_CALLBACK(update_banners), ex->page, 0);
    g_signal_connect(gdk_display_get_clipboard(gdk_display_get_default()),
                     "changed", G_CALLBACK(clipboard_changed), ex);
    update_banners(tv, ex->page);
    folder_show(ex->folder, "/", NULL);
    return ex->page;
}
