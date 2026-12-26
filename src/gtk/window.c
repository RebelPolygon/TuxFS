/* TuxFS - the main window: list of vaults, unlocking, toasts.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "ui.h"

static GtkWindow *window;
static GtkWidget *sidebar, *list, *stack, *toast_box, *toast_label;
static GtkWidget *content;          /* next to the sidebar: the stack */
static GtkWidget *activity;         /* at the bottom of either */
static TfVault *current;            /* selected; a reference */

GtkWindow *main_window(void)
{
    return window;
}

/* ======================================================================== */
/* Toasts                                                                    */
/* ======================================================================== */

static gboolean toast_hide(gpointer data)
{
    *(guint *)data = 0;
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast_box), FALSE);
    return G_SOURCE_REMOVE;
}

void front_toast(const char *text)
{
    static guint timer;
    if (!toast_box) {
        g_printerr("tuxfs: %s\n", text);
        return;
    }
    gtk_label_set_text(GTK_LABEL(toast_label), text);
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast_box), TRUE);
    if (timer)
        g_source_remove(timer);
    timer = g_timeout_add(3000 + 40 * (guint)strlen(text), toast_hide, &timer);
}

/* ======================================================================== */
/* Vault actions, shared by all menus                                        */
/* ======================================================================== */

static void show_page(TfVault *tv);

Explorer *main_window_explorer(TfVault *tv)
{
    GtkWidget *w = gtk_stack_get_child_by_name(GTK_STACK(stack), tv->id);
    return w ? explorer_of(w) : NULL;
}

void main_window_lock(void)
{
    if (current && current->vault)
        vault_act(current, "lock");
}

static void vault_action(GSimpleAction *action, GVariant *param, gpointer tv)
{
    vault_act(tv, g_action_get_name(G_ACTION(action)));
}

static void add_vault_actions(GtkWidget *w, TfVault *tv)
{
    g_autoptr(GSimpleActionGroup) group = g_simple_action_group_new();
    const char *name;
    for (guint i = 0; (name = vault_action_name(i)); i++) {
        bool on;
        g_autoptr(GSimpleAction) a =
            vault_action_is_on(tv, name, &on)
                ? g_simple_action_new_stateful(name, NULL, g_variant_new_boolean(on))
                : g_simple_action_new(name, NULL);
        g_signal_connect_object(a, "activate", G_CALLBACK(vault_action), tv, 0);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(a));
    }
    gtk_widget_insert_action_group(w, "v", G_ACTION_GROUP(group));
}

GMenuModel *vault_menu(TfVault *tv)
{
    g_autoptr(GArray) all = vault_actions(tv);
    GMenu *menu = g_menu_new(), *section = NULL;
    for (guint i = 0; i < all->len; i++) {
        const VaultAction *a = &g_array_index(all, VaultAction, i);
        if (!section || !a->name) {
            section = g_menu_new();
            g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
            g_object_unref(section);        /* the menu keeps it */
        }
        g_autofree char *action = a->name ? g_strconcat("v.", a->name, NULL) : NULL;
        if (action)
            g_menu_append(section, a->label, action);
    }
    return G_MENU_MODEL(menu);
}

/* ======================================================================== */
/* The page of a locked vault                                                */
/* ======================================================================== */

typedef struct {
    TfVault       *tv;
    GtkWidget     *page, *entry, *save, *unlock, *use_key, *error, *spinner;
    GtkWidget     *title, *place, *chips, *missing, *reset, *unlock_label;
    guint          timer;           /* while there is progress to show */
    VaultOpenFlags flags;
} LockedPage;

static void page_unlock(LockedPage *p, bool with_key);

void front_retry(TfVault *tv, VaultOpenFlags flags)
{
    GtkWidget *w = gtk_stack_get_child_by_name(GTK_STACK(stack), tv->id);
    LockedPage *p = w ? g_object_get_data(G_OBJECT(w), "locked-page") : NULL;
    if (p) {
        p->flags |= flags;
        const char *text = gtk_editable_get_text(GTK_EDITABLE(p->entry));
        page_unlock(p, !*text);
    }
}

static void page_unlocked(TfVault *tv, GError *error, gpointer data)
{
    GtkWidget *w = gtk_stack_get_child_by_name(GTK_STACK(stack), tv->id);
    LockedPage *p = w ? g_object_get_data(G_OBJECT(w), "locked-page") : NULL;
    if (!error) {
        guard_activity();
        return;                     /* the page is gone by now */
    }
    if (!p)
        return;
    if (vault_can_overrule(error)) {
        vault_tell_error(tv, error);
        return;                     /* keeps the password for another try */
    }
    gtk_label_set_text(GTK_LABEL(p->error), error->message);
    gtk_widget_set_visible(p->error, TRUE);
    gtk_widget_grab_focus(p->entry);
    gtk_editable_select_region(GTK_EDITABLE(p->entry), 0, -1);
}

static void page_unlock(LockedPage *p, bool with_key)
{
    const char *text = gtk_editable_get_text(GTK_EDITABLE(p->entry));
    if (p->tv->busy)
        return;
    if (!with_key && !*text) {
        gtk_widget_grab_focus(p->entry);
        return;
    }
    gtk_widget_set_visible(p->error, FALSE);
    tf_vault_unlock(p->tv, with_key ? NULL : text,
                    gtk_check_button_get_active(GTK_CHECK_BUTTON(p->save)),
                    p->flags, page_unlocked, NULL);
}

static void unlock_clicked(GtkWidget *w, gpointer data)
{
    page_unlock(data, false);
}

static void use_key_clicked(GtkWidget *w, gpointer data)
{
    page_unlock(data, true);
}

static GtkWidget *chip(const char *text, const char *kind)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "chip");
    if (kind)
        gtk_widget_add_css_class(l, kind);
    return l;
}

static gboolean show_step(gpointer data)
{
    LockedPage *p = data;
    int done = g_atomic_int_get(&p->tv->step_done);
    int all = g_atomic_int_get(&p->tv->step_total);
    if (!p->tv->busy || !p->tv->step) {
        gtk_label_set_text(GTK_LABEL(p->unlock_label), "Unlock");
        p->timer = 0;
        return G_SOURCE_REMOVE;
    }
    g_autofree char *text =
        all > 0 ? g_strdup_printf("%s… %d %%", p->tv->step,
                                  (int)MIN(100, 100.0 * done / all))
                : g_strdup_printf("%s…", p->tv->step);
    gtk_label_set_text(GTK_LABEL(p->unlock_label), text);
    return G_SOURCE_CONTINUE;
}

static void locked_page_free(gpointer data)
{
    LockedPage *p = data;
    g_clear_handle_id(&p->timer, g_source_remove);
    g_free(p);
}

static void locked_page_update(TfVault *tv, gpointer page)
{
    LockedPage *p = g_object_get_data(G_OBJECT(page), "locked-page");
    GtkWidget *w;
    g_autofree char *place = home_relative(tv->path);
    bool there = vault_is_there(tv);
    bool key = tv->has_saved_key && settings.allow_saved_keys;
    gtk_label_set_text(GTK_LABEL(p->title), tv->name);
    gtk_label_set_text(GTK_LABEL(p->place), place);
    while ((w = gtk_widget_get_first_child(p->chips)))
        gtk_box_remove(GTK_BOX(p->chips), w);
    gtk_box_append(GTK_BOX(p->chips), chip(vault_type_name(tv->type), NULL));
    if (tv->packed)
        gtk_box_append(GTK_BOX(p->chips), chip("one file", NULL));
    if (tv->repair)
        gtk_box_append(GTK_BOX(p->chips), chip("repair data", "accent"));
    if (tv->read_only)
        gtk_box_append(GTK_BOX(p->chips), chip("read-only", "warn"));
    if (tv->busy && tv->step && !p->timer)
        p->timer = g_timeout_add(100, show_step, p);
    if (tv->busy || p->timer)
        show_step(p);
    gtk_widget_set_visible(p->missing, !there);
    gtk_widget_set_visible(p->spinner, tv->busy);
    gtk_spinner_set_spinning(GTK_SPINNER(p->spinner), tv->busy);
    gtk_widget_set_sensitive(p->entry, there);
    gtk_editable_set_editable(GTK_EDITABLE(p->entry), !tv->busy);
    gtk_widget_set_sensitive(p->unlock, !tv->busy && there);
    gtk_widget_set_sensitive(p->use_key, !tv->busy && there);
    gtk_widget_set_visible(p->use_key, key);
    gtk_widget_set_visible(p->save, settings.allow_saved_keys && !key);
    gtk_widget_set_visible(p->reset, tv->type == VAULT_GOCRYPTFS);
    if (key)
        gtk_widget_remove_css_class(p->unlock, "suggested");
    else
        gtk_widget_add_css_class(p->unlock, "suggested");
}

static gboolean dropped_outside(GtkDropTarget *t, const GValue *value, double x, double y,
                                gpointer data)
{
    TfVault *tv = g_object_get_data(G_OBJECT(t), "vault");
    GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
    files_dropped_outside(tv, files);
    g_slist_free(files);
    return TRUE;
}

/* On a page that shows no files. tv: the locked one it is about, or NULL. */
static void accept_vaults(GtkWidget *page, TfVault *tv)
{
    GtkDropTarget *t = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    if (tv)
        g_object_set_data_full(G_OBJECT(t), "vault", g_object_ref(tv), g_object_unref);
    g_signal_connect(t, "drop", G_CALLBACK(dropped_outside), NULL);
    gtk_widget_add_controller(page, GTK_EVENT_CONTROLLER(t));
}

static GMenuModel *locked_menu(gpointer tv)
{
    GMenuModel *m = vault_menu(tv);
    menu_add_general(G_MENU(m));
    return m;
}

static GtkWidget *locked_page_new(TfVault *tv)
{
    LockedPage *p = g_new0(LockedPage, 1);
    p->tv = tv;
    p->page = vbox(0);
    GtkWidget *header = header_new(HEADER_PAGE), *scroll = gtk_scrolled_window_new();
    GtkWidget *box = vbox(10), *avatar = icon_new(ICON("lock"), 48);
    g_object_set_data_full(G_OBJECT(p->page), "locked-page", p, locked_page_free);

    gtk_header_bar_pack_end(GTK_HEADER_BAR(header),
                            live_menu_button(ICON("menu"), "Vault options", locked_menu, tv));

    gtk_widget_add_css_class(avatar, "avatar");
    gtk_widget_add_css_class(avatar, "large");
    gtk_widget_set_halign(avatar, GTK_ALIGN_CENTER);
    p->title = gtk_label_new(NULL);
    gtk_widget_add_css_class(p->title, "title-1");
    gtk_label_set_ellipsize(GTK_LABEL(p->title), PANGO_ELLIPSIZE_END);
    p->place = gtk_label_new(NULL);
    gtk_widget_add_css_class(p->place, "dim");
    gtk_label_set_ellipsize(GTK_LABEL(p->place), PANGO_ELLIPSIZE_MIDDLE);
    p->chips = hbox(6);
    gtk_widget_set_halign(p->chips, GTK_ALIGN_CENTER);
    p->missing = wrapped_label(
        tv->packed ? "The vault's file is not there. Is a drive not connected, or was it "
                     "moved?"
                   : "The vault's folder is not there. Is a drive not connected, or was "
                     "it moved?", "warn");
    gtk_label_set_justify(GTK_LABEL(p->missing), GTK_JUSTIFY_CENTER);
    gtk_label_set_xalign(GTK_LABEL(p->missing), 0.5);

    p->use_key = gtk_button_new();
    GtkWidget *inner = hbox(8);
    gtk_widget_set_halign(inner, GTK_ALIGN_CENTER);
    box_add(inner, icon_new(ICON("key"), 16),
            gtk_label_new("Unlock with the saved key"), NULL);
    gtk_button_set_child(GTK_BUTTON(p->use_key), inner);
    gtk_widget_add_css_class(p->use_key, "suggested");
    gtk_widget_add_css_class(p->use_key, "big");
    g_signal_connect(p->use_key, "clicked", G_CALLBACK(use_key_clicked), p);

    p->entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(p->entry), TRUE);
    g_object_set(p->entry, "placeholder-text", "Password", NULL);
    name_widget(p->entry, "Password");
    g_signal_connect(p->entry, "activate", G_CALLBACK(unlock_clicked), p);
    p->save = gtk_check_button_new_with_label("Save the key in the keyring");
    p->error = wrapped_label("", "error");
    gtk_widget_set_visible(p->error, FALSE);
    p->unlock = gtk_button_new();
    inner = hbox(8);
    gtk_widget_set_halign(inner, GTK_ALIGN_CENTER);
    p->spinner = gtk_spinner_new();
    p->unlock_label = gtk_label_new("Unlock");
    gtk_widget_add_css_class(p->unlock_label, "numeric");
    box_add(inner, p->spinner, p->unlock_label, NULL);
    gtk_button_set_child(GTK_BUTTON(p->unlock), inner);
    gtk_widget_add_css_class(p->unlock, "big");
    g_signal_connect(p->unlock, "clicked", G_CALLBACK(unlock_clicked), p);
    p->reset = text_button("Forgot the password?", "link");
    gtk_widget_set_halign(p->reset, GTK_ALIGN_CENTER);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(p->reset), "v.reset");

    box_add(box, avatar, p->title, p->place, p->chips, p->missing, p->use_key,
            p->entry, p->save, p->error, p->unlock, p->reset, NULL);
    gtk_widget_set_margin_top(p->use_key, 14);
    gtk_widget_set_margin_top(p->entry, 6);
    gtk_widget_set_size_request(box, scaled(340), -1);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(box, TRUE);
    gtk_widget_set_margin_bottom(box, 60);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), box);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    box_add(p->page, header, scroll, NULL);
    g_signal_connect_object(tv, "changed", G_CALLBACK(locked_page_update),
                            p->page, G_CONNECT_DEFAULT);
    accept_vaults(p->page, tv);
    locked_page_update(tv, p->page);
    return p->page;
}

/* ======================================================================== */
/* Pages                                                                     */
/* ======================================================================== */

static GtkWidget *welcome_page(void)
{
    GtkWidget *page = vbox(0), *box = vbox(12), *buttons = hbox(10);
    GtkWidget *header = header_new(HEADER_PAGE);
    g_autoptr(GMenu) menu = g_menu_new();
    GtkWidget *logo = gtk_image_new_from_resource(
        "/org/tuxfs/TuxFS/icons/128x128/apps/org.tuxfs.TuxFS.png");
    GtkWidget *title = gtk_label_new("Welcome to TuxFS");
    GtkWidget *text = wrapped_label(
        "A vault is a folder of encrypted files, in the gocryptfs or CryFS "
        "format. You can look at them right here without a decrypted copy ever "
        "touching the disk, or mount the vault as a normal folder.", "dim");
    GtkWidget *create = text_button("Create a vault", "suggested");
    GtkWidget *add = text_button("Add an existing one", NULL);
    gtk_image_set_pixel_size(GTK_IMAGE(logo), 128);
    gtk_widget_add_css_class(title, "title-1");
    gtk_label_set_justify(GTK_LABEL(text), GTK_JUSTIFY_CENTER);
    gtk_label_set_xalign(GTK_LABEL(text), 0.5);
    gtk_widget_add_css_class(create, "big");
    gtk_widget_add_css_class(add, "big");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(create), "app.create");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(add), "app.add");
    gtk_widget_set_halign(buttons, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(buttons, 12);
    GtkWidget *file = text_button("Open a vault file (.tuxvault)", "link");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(file), "app.add-file");
    gtk_widget_set_halign(file, GTK_ALIGN_CENTER);
    box_add(buttons, create, add, NULL);
    box_add(box, logo, title, text, buttons, file, NULL);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(box, TRUE);
    gtk_widget_set_margin_bottom(box, 48);
    menu_add_general(menu);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header),
                            menu_button(ICON("menu"), "More", G_MENU_MODEL(menu)));
    box_add(page, header, box, NULL);
    accept_vaults(page, NULL);
    return page;
}

/* ======================================================================== */
/* The list of vaults and the page next to it                                */
/* ======================================================================== */

/* A window less wide than this shows either the list or the page... */
#define NARROW 760
/* ...and less wide than this, the page without some of its buttons. */
#define SMALL  560
#define LIST_WIDTH 268

static bool narrow, list_wanted;    /* wanted: while it is narrow */
static GtkWidget *roomy;            /* never shown, only its "visible" matters */

/* Side by side, but for the smallest size of the window, only the wider of the two
 * counts. Otherwise a wide window could not become a narrow one at once. */
static void parts_measure(GtkWidget *box, GtkOrientation o, int for_size, int *min,
                          int *natural, int *min_baseline, int *natural_baseline)
{
    *min = *natural = 0;
    for (GtkWidget *w = gtk_widget_get_first_child(box); w;
         w = gtk_widget_get_next_sibling(w)) {
        int m = 0, n = 0;
        if (gtk_widget_should_layout(w))
            gtk_widget_measure(w, o, -1, &m, &n, NULL, NULL);
        *min = MAX(*min, m);
        *natural = o == GTK_ORIENTATION_HORIZONTAL ? *natural + n : MAX(*natural, n);
    }
}

static void parts_allocate(GtkWidget *box, int width, int height, int baseline)
{
    bool mirrored = gtk_widget_get_direction(box) == GTK_TEXT_DIR_RTL;
    int of_list = 0, min = 0;
    if (gtk_widget_should_layout(sidebar)) {
        of_list = width;
        if (gtk_widget_should_layout(content))
            gtk_widget_get_size_request(sidebar, &of_list, NULL);
        gtk_widget_allocate(sidebar, of_list, height, -1,
                            gsk_transform_translate(NULL, &GRAPHENE_POINT_INIT(
                                mirrored ? (float)(width - of_list) : 0, 0)));
    }
    if (!gtk_widget_should_layout(content))
        return;
    gtk_widget_measure(content, GTK_ORIENTATION_HORIZONTAL, -1, &min, NULL, NULL, NULL);
    gtk_widget_allocate(content, MAX(width - of_list, min), height, -1,
                        gsk_transform_translate(NULL, &GRAPHENE_POINT_INIT(
                            mirrored ? 0 : (float)of_list, 0)));
}

static void focus_page(void)
{
    GtkWidget *page = current ? gtk_stack_get_child_by_name(GTK_STACK(stack), current->id)
                              : NULL;
    LockedPage *p = page ? g_object_get_data(G_OBJECT(page), "locked-page") : NULL;
    if (p)
        gtk_widget_grab_focus(current->has_saved_key ? p->use_key : p->entry);
    else if (page)
        explorer_focus(explorer_of(page));
}

static void arrange(void)
{
    bool full = main_window_is_fullscreen();
    bool with_list = !full && (narrow ? list_wanted : settings.sidebar);
    GtkWidget *place = with_list || full ? sidebar : content;
    GtkWidget *focus = gtk_window_get_focus(window);
    bool loses_focus = focus && !with_list && gtk_widget_is_ancestor(focus, sidebar);
    gtk_widget_set_visible(sidebar, with_list);
    gtk_widget_set_visible(content, !(narrow && with_list));
    if (gtk_widget_get_parent(activity) != place) {
        g_object_ref(activity);
        if (gtk_widget_get_parent(activity))
            gtk_box_remove(GTK_BOX(gtk_widget_get_parent(activity)), activity);
        gtk_box_append(GTK_BOX(place), activity);
        g_object_unref(activity);
    }
    if (loses_focus)
        focus_page();
}

void main_window_toggle_list(void)
{
    if (main_window_is_fullscreen())
        return;
    if (narrow) {
        list_wanted = !list_wanted;
    } else {
        settings.sidebar = !settings.sidebar;
        settings_save();
    }
    arrange();
    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
    if (gtk_widget_get_visible(sidebar) && row)
        gtk_widget_grab_focus(GTK_WIDGET(row));
}

/* A vault was chosen: its page is what matters now. */
static void to_page(void)
{
    if (!narrow || !list_wanted)
        return;
    list_wanted = false;
    arrange();
}

void main_window_stand_in(GtkWidget *w, bool for_list)
{
    g_object_bind_property(for_list ? content : sidebar, "visible", w, "visible",
                           G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN);
}

void main_window_if_roomy(GtkWidget *w)
{
    g_object_bind_property(roomy, "visible", w, "visible", G_BINDING_SYNC_CREATE);
}

GtkWidget *list_button(void)
{
    return icon_button(ICON("sidebar"), "Show the vaults (F9)", "app.sidebar");
}

static guint width_idle;

static void width_check(gpointer unused)
{
    int width = gtk_widget_get_width(GTK_WIDGET(window));
    bool now = width > 0 && width < scaled(NARROW);
    width_idle = 0;
    gtk_widget_set_visible(roomy, width >= scaled(SMALL));
    if (now == narrow || main_window_is_fullscreen())
        return;
    narrow = now;
    list_wanted = false;
    arrange();
}

/* What is visible cannot change right here, in the middle of a layout. */
static void laid_out(GdkSurface *s, int width, int height, gpointer data)
{
    if (!width_idle)
        width_idle = g_idle_add_once(width_check, NULL);
}

static void realized(GtkWidget *w, gpointer data)
{
    g_signal_connect(gtk_native_get_surface(GTK_NATIVE(w)), "layout",
                     G_CALLBACK(laid_out), NULL);
}

static gboolean remove_page(gpointer page)
{
    if (gtk_widget_get_parent(page) == stack)
        gtk_stack_remove(GTK_STACK(stack), page);
    g_object_unref(page);
    return G_SOURCE_REMOVE;
}

/* A vault has one page: the unlock form, or the explorer. */
static void show_page(TfVault *tv)
{
    if (!tv) {
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "welcome");
        return;
    }
    GtkWidget *old = gtk_stack_get_child_by_name(GTK_STACK(stack), tv->id);
    bool is_locked = old && g_object_get_data(G_OBJECT(old), "locked-page");
    if (!old || is_locked == (tv->vault != NULL)) {
        if (old) {
            /* Let it fade out, but under another name. */
            static guint n;
            g_autofree char *name = g_strdup_printf("old %u", ++n);
            gtk_stack_page_set_name(gtk_stack_get_page(GTK_STACK(stack), old), name);
            gtk_widget_set_sensitive(old, FALSE);
            Explorer *ex = explorer_of(old);
            if (ex)
                explorer_close_viewer(ex);
            g_timeout_add(250, remove_page, g_object_ref(old));
        }
        old = tv->vault ? explorer_new(tv) : locked_page_new(tv);
        gtk_stack_add_named(GTK_STACK(stack), old, tv->id);
    }
    add_vault_actions(old, tv);     /* states of the check items */
    if (tv == current) {
        gtk_stack_set_visible_child_name(GTK_STACK(stack), tv->id);
        /* Not while somebody goes through the list with the arrow keys. */
        GtkWidget *focus = gtk_window_get_focus(window);
        if (g_object_get_data(G_OBJECT(old), "locked-page") &&
            !(focus && gtk_widget_is_ancestor(focus, list)))
            focus_page();
    }
}

void front_select(TfVault *tv)
{
    guint pos;
    to_page();
    if (tv && g_list_store_find(G_LIST_STORE(vaults()), tv, &pos))
        gtk_list_box_select_row(
            GTK_LIST_BOX(list),
            gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), (int)pos));
    if (tv && tv == current)
        focus_page();
}

/* ======================================================================== */
/* Sidebar                                                                   */
/* ======================================================================== */

typedef struct {
    GtkWidget *avatar, *name, *info, *spinner, *lock;
} Row;

static void row_update(TfVault *tv, gpointer widget)
{
    Row *r = g_object_get_data(G_OBJECT(widget), "row");
    GtkWidget *row = gtk_widget_get_ancestor(widget, GTK_TYPE_LIST_BOX_ROW);
    bool open = tv->vault != NULL;
    gtk_label_set_text(GTK_LABEL(r->name), tv->name);
    g_autofree char *info = g_strdup_printf(
        "%s · %s", vault_type_name(tv->type),
        tv->mount ? "mounted" : open ? "unlocked"
        : tv->busy && tv->step ? "one moment…" : "locked");
    gtk_label_set_text(GTK_LABEL(r->info), info);
    gtk_image_set_from_icon_name(GTK_IMAGE(r->avatar),
                                 tv->mount ? ICON("mount")
                                 : open    ? ICON("unlock") : ICON("lock"));
    if (open)
        gtk_widget_add_css_class(r->avatar, "open");
    else
        gtk_widget_remove_css_class(r->avatar, "open");
    gtk_widget_set_visible(r->spinner, tv->busy);
    gtk_spinner_set_spinning(GTK_SPINNER(r->spinner), tv->busy);
    gtk_widget_set_visible(r->lock, open && !tv->busy);
    add_vault_actions(widget, tv);  /* states of the check items */
    g_autofree char *spoken = g_strdup_printf("%s, %s", tv->name, info);
    if (row)
        name_widget(row, spoken);
    /* The page follows the state too. */
    if (row && (tv == current ||
                gtk_stack_get_child_by_name(GTK_STACK(stack), tv->id)))
        show_page(tv);
}

static void menu_closed(GtkWidget *pop, gpointer data)
{
    /* Not right away: the chosen action has yet to run. */
    g_idle_add_once((GSourceOnceFunc)gtk_widget_unparent, pop);
}

static void row_menu(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    g_autoptr(GMenuModel) menu = vault_menu(data);
    GtkWidget *pop = gtk_popover_menu_new_from_model(menu);
    gtk_widget_set_parent(pop, w);
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
    gtk_widget_set_halign(pop, GTK_ALIGN_START);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop),
                                &(GdkRectangle){(int)x, (int)y, 1, 1});
    g_signal_connect(pop, "closed", G_CALLBACK(menu_closed), NULL);
    gtk_popover_popup(GTK_POPOVER(pop));
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}

/* ---- dragging a vault to another place in the list ---- */

static bool reordering;             /* rows go and come back; ignore that */

static GdkContentProvider *row_drag(GtkDragSource *s, double x, double y, gpointer tv)
{
    return gdk_content_provider_new_typed(TF_TYPE_VAULT, tv);
}

static void row_drag_begin(GtkDragSource *s, GdkDrag *drag, gpointer tv)
{
    GtkWidget *l = gtk_label_new(TF_VAULT(tv)->name);
    gtk_widget_add_css_class(l, "dragged");
    gtk_drag_icon_set_child(GTK_DRAG_ICON(gtk_drag_icon_get_for_drag(drag)), l);
    gdk_drag_set_hotspot(drag, -14, -10);
}

static void row_drop_mark(GtkWidget *row, const char *side)
{
    static const char *const marks[] = {"drop-above", "drop-below"};
    for (guint i = 0; i < G_N_ELEMENTS(marks); i++)
        if (side && g_str_equal(side, marks[i]))
            gtk_widget_add_css_class(row, marks[i]);
        else
            gtk_widget_remove_css_class(row, marks[i]);
}

static GdkDragAction row_drop_motion(GtkDropTarget *t, double x, double y, gpointer tv)
{
    GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    row_drop_mark(row, y < gtk_widget_get_height(row) / 2.0 ? "drop-above"
                                                            : "drop-below");
    return GDK_ACTION_MOVE;
}

static void row_drop_leave(GtkDropTarget *t, gpointer tv)
{
    row_drop_mark(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t)), NULL);
}

static gboolean row_drop(GtkDropTarget *t, const GValue *value, double x, double y,
                         gpointer tv)
{
    GtkWidget *row = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    GListStore *l = G_LIST_STORE(vaults());
    g_autoptr(TfVault) moved = g_value_dup_object(value);
    g_autoptr(TfVault) shown = current ? g_object_ref(current) : NULL;
    guint from, to;
    row_drop_mark(row, NULL);
    if (!moved || !g_list_store_find(l, moved, &from) || !g_list_store_find(l, tv, &to))
        return FALSE;
    if (y >= gtk_widget_get_height(row) / 2.0)
        to++;                       /* the gap below */
    if (to > from)
        to--;                       /* as the moved one leaves its place */
    if (to == from)
        return TRUE;
    /* In one step, so nobody sees the list without it. */
    guint lo = MIN(from, to), n = MAX(from, to) - lo + 1;
    g_autoptr(GPtrArray) order = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = lo; i < lo + n; i++)
        if (i != from)
            g_ptr_array_add(order, g_list_model_get_item(G_LIST_MODEL(l), i));
    g_ptr_array_insert(order, (int)(to - lo), g_object_ref(moved));
    reordering = true;
    g_list_store_splice(l, lo, n, order->pdata, n);
    front_select(shown);
    reordering = false;
    vaults_save();
    return TRUE;
}

static GtkWidget *row_create(gpointer item, gpointer data)
{
    TfVault *tv = item;
    Row *r = g_new0(Row, 1);
    GtkWidget *box = hbox(11), *text = vbox(1);
    r->avatar = icon_new(ICON("lock"), 18);
    gtk_widget_add_css_class(r->avatar, "avatar");
    gtk_widget_set_valign(r->avatar, GTK_ALIGN_CENTER);
    r->name = label_new("", "heading");
    r->info = label_new("", "caption");
    r->spinner = gtk_spinner_new();
    r->lock = icon_button(ICON("lock"), "Lock this vault", "v.lock");
    gtk_widget_set_hexpand(text, TRUE);
    gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
    box_add(text, r->name, r->info, NULL);
    box_add(box, r->avatar, text, r->spinner, r->lock, NULL);
    g_object_set_data_full(G_OBJECT(box), "row", r, g_free);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
    g_signal_connect_object(click, "pressed", G_CALLBACK(row_menu), tv, 0);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(click));
    g_signal_connect_object(tv, "changed", G_CALLBACK(row_update), box, 0);
    GtkWidget *row = gtk_list_box_row_new();
    row_update(tv, box);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    g_autofree char *spoken = g_strdup_printf(
        "%s, %s", tv->name, gtk_label_get_text(GTK_LABEL(r->info)));
    name_widget(row, spoken);

    GtkDragSource *drag = drag_source_add(row, GDK_ACTION_MOVE);
    g_signal_connect(drag, "prepare", G_CALLBACK(row_drag), tv);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(row_drag_begin), tv);
    GtkDropTarget *drop = gtk_drop_target_new(TF_TYPE_VAULT, GDK_ACTION_MOVE);
    g_signal_connect(drop, "motion", G_CALLBACK(row_drop_motion), tv);
    g_signal_connect(drop, "leave", G_CALLBACK(row_drop_leave), tv);
    g_signal_connect(drop, "drop", G_CALLBACK(row_drop), tv);
    gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(drop));
    explorer_accept_drops(row, tv);
    return row;
}

static void row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    if (reordering && !row)
        return;
    g_clear_object(&current);
    if (row)
        current = g_list_model_get_item(
            vaults(), (guint)gtk_list_box_row_get_index(row));
    show_page(current);
}

/* By a click, or Return. */
static void row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    to_page();
    focus_page();
}

static void list_changed(GListModel *m, guint pos, guint removed, guint added,
                         gpointer data)
{
    /* Pages of vaults that are gone. */
    GtkWidget *w = gtk_widget_get_first_child(stack), *next;
    for (; w; w = next) {
        next = gtk_widget_get_next_sibling(w);
        const char *name = gtk_stack_page_get_name(
            gtk_stack_get_page(GTK_STACK(stack), w));
        bool known = !name || !*name || g_str_equal(name, "welcome");
        for (guint i = 0; !known && i < g_list_model_get_n_items(m); i++) {
            g_autoptr(TfVault) tv = g_list_model_get_item(m, i);
            known = g_str_equal(tv->id, name);
        }
        if (!known)
            gtk_stack_remove(GTK_STACK(stack), w);
    }
}

static gboolean folder_dropped(GtkDropTarget *t, const GValue *value, double x,
                               double y, gpointer data)
{
    GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
    if (!vaults_add_files(files))
        tell("There is no vault among these",
             "To put files into a vault, drop them on its name in this list, or into the "
             "folder where they belong.");
    g_slist_free(files);
    return TRUE;
}

static void sidebar_fill(GtkWidget *box)
{
    GtkWidget *header = header_new(HEADER_LIST);
    GtkWidget *brand = label_new("TuxFS", "brand");
    GtkWidget *scroll = gtk_scrolled_window_new(), *add = gtk_menu_button_new();
    g_autoptr(GMenu) menu = g_menu_new();
    gtk_widget_add_css_class(box, "sidebar");
    gtk_widget_set_size_request(box, scaled(LIST_WIDTH), -1);
    gtk_widget_set_margin_start(brand, 8);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), brand);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header),
                            icon_button(ICON("settings"), "Settings", "app.prefs"));
    g_menu_append(menu, "Create a new vault…", "app.create");
    g_menu_append(menu, "Add an existing vault…", "app.add");
    g_menu_append(menu, "Open a vault file…", "app.add-file");
    gtk_menu_button_set_child(GTK_MENU_BUTTON(add), icon_new(ICON("add"), 16));
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(add), G_MENU_MODEL(menu));
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(add), FALSE);
    gtk_widget_add_css_class(add, "icon");
    gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(add, "Add a vault");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), add);

    list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_SINGLE);
    gtk_list_box_bind_model(GTK_LIST_BOX(list), vaults(), row_create, NULL, NULL);
    g_signal_connect(list, "row-selected", G_CALLBACK(row_selected), NULL);
    g_signal_connect(list, "row-activated", G_CALLBACK(row_activated), NULL);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    GtkDropTarget *drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(folder_dropped), NULL);
    gtk_widget_add_controller(box, GTK_EVENT_CONTROLLER(drop));

    box_add(box, header, scroll, NULL);
}

/* ---- what is running ---------------------------------------------------------------------- */

typedef struct {
    GtkWidget *row, *file, *bar, *detail, *percent, *rest;
} Progressing;

static void stop_clicked(GtkButton *b, gpointer data)
{
    gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
    activity_stop(data);
}

static GtkWidget *middle_label(const char *text, const char *css_class)
{
    GtkWidget *l = label_new(text, css_class);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
    return l;
}

void front_activity_begin(ActivityView *a)
{
    Progressing *p = a->front = g_new(Progressing, 1);
    GtkWidget *cancel = icon_button(ICON("close"), "Cancel", NULL);
    GtkWidget *top = hbox(6), *numbers = hbox(8), *title = middle_label(a->what, "heading");
    p->row = vbox(5);
    p->file = middle_label("", "caption");
    p->bar = gtk_progress_bar_new();
    p->detail = label_new("", "caption");
    p->percent = gtk_label_new("");
    p->rest = label_new("", "caption");
    gtk_widget_add_css_class(p->row, "activity");
    gtk_widget_add_css_class(p->percent, "caption");
    for (int i = 0; i < 3; i++)
        gtk_widget_add_css_class(i == 0 ? p->detail : i == 1 ? p->percent : p->rest, "numeric");
    gtk_widget_set_hexpand(title, TRUE);
    gtk_widget_set_hexpand(p->detail, TRUE);
    gtk_widget_set_visible(p->file, FALSE);
    gtk_widget_set_visible(p->rest, FALSE);
    name_widget(p->bar, a->what);
    box_add(top, title, cancel, NULL);
    box_add(numbers, p->detail, p->percent, NULL);
    box_add(p->row, top, p->file, p->bar, numbers, p->rest, NULL);
    g_signal_connect(cancel, "clicked", G_CALLBACK(stop_clicked), a);
    gtk_box_append(GTK_BOX(activity), p->row);
}

/* A line that was there once stays, or all of it would jump. */
static void set_line(GtkWidget *label, const char *text)
{
    gtk_label_set_text(GTK_LABEL(label), text ? text : "");
    if (text && *text)
        gtk_widget_set_visible(label, TRUE);
}

void front_activity_update(ActivityView *a)
{
    Progressing *p = a->front;
    char percent[8] = "";
    if (a->part < 0)
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(p->bar));
    else
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(p->bar), a->part);
    if (a->part >= 0)
        g_snprintf(percent, sizeof percent, "%d %%", (int)(a->part * 100));
    gtk_label_set_text(GTK_LABEL(p->detail), a->detail);
    gtk_label_set_text(GTK_LABEL(p->percent), percent);
    set_line(p->file, a->file);
    set_line(p->rest, a->rest);
}

void front_activity_end(ActivityView *a)
{
    Progressing *p = a->front;
    gtk_box_remove(GTK_BOX(activity), p->row);
    g_free(p);
}

void front_progress(int percent)
{
    g_autofree char *title = percent < 0 ? g_strdup("TuxFS")
                                         : g_strdup_printf("%d %% – TuxFS", percent);
    if (window)
        gtk_window_set_title(window, title);
}

/* ======================================================================== */
/* The window itself                                                         */
/* ======================================================================== */

static bool fullscreen_ours;        /* and not from the window manager */

void main_window_end_fullscreen(void)
{
    fullscreen_ours = false;
    gtk_window_unfullscreen(window);
}

void main_window_fullscreen(bool on)
{
    if (on) {
        fullscreen_ours = true;
        gtk_window_fullscreen(window);
    } else if (fullscreen_ours) {
        main_window_end_fullscreen();
    }
}

void main_window_toggle_fullscreen(void)
{
    if (main_window_is_fullscreen())
        main_window_end_fullscreen();
    else
        main_window_fullscreen(true);
}

bool main_window_is_fullscreen(void)
{
    return gtk_window_is_fullscreen(window);
}

/* Its size, whenever it goes away. */
void main_window_remember(void)
{
    if (!window || !gtk_widget_get_visible(GTK_WIDGET(window)))
        return;
    settings.maximized = gtk_window_is_maximized(window);
    if (!settings.maximized && !main_window_is_fullscreen())
        gtk_window_get_default_size(window, &settings.width, &settings.height);
    settings_save();
}

static gboolean close_request(GtkWindow *w, gpointer data)
{
    leave_window();
    return TRUE;
}

static char *token;                 /* for coming to the front */

void front_token(const char *new)
{
    g_free(token);
    token = g_strdup(new);
}

/* Until this is done, some desktops show that they wait for it. */
static void use_token(void)
{
    if (token)
        gtk_window_set_startup_id(window, token);
    g_clear_pointer(&token, g_free);
}

void front_show(void)
{
    gtk_widget_set_visible(GTK_WIDGET(window), TRUE);
    use_token();
    gtk_window_present(window);
}

void main_window_hide(void)
{
    use_token();
    main_window_remember();
    gtk_widget_set_visible(GTK_WIDGET(window), FALSE);
}

/* Whether a key is one for writing text. Some of these get here although the field has
 * made use of them, such as Ctrl+A. */
static bool is_for_text(guint key, GdkModifierType state)
{
    static const guint with_ctrl[] = {
        GDK_KEY_a, GDK_KEY_c, GDK_KEY_v, GDK_KEY_x, GDK_KEY_y, GDK_KEY_z,
        GDK_KEY_BackSpace, GDK_KEY_Delete, GDK_KEY_KP_Delete, GDK_KEY_Left,
        GDK_KEY_Right, GDK_KEY_Up, GDK_KEY_Down, GDK_KEY_Home, GDK_KEY_End};
    if (state & GDK_ALT_MASK || key == GDK_KEY_Escape ||
        (key >= GDK_KEY_F1 && key <= GDK_KEY_F35))
        return false;
    if (!(state & GDK_CONTROL_MASK))
        return true;
    for (guint i = 0; i < G_N_ELEMENTS(with_ctrl); i++)
        if (gdk_keyval_to_lower(key) == with_ctrl[i])
            return true;
    return false;
}

static gboolean window_key(GtkEventControllerKey *c, guint key, guint code,
                           GdkModifierType state, gpointer early)
{
    Explorer *ex = current ? main_window_explorer(current) : NULL;
    GtkWidget *focus = gtk_window_get_focus(window);
    /* An open menu has the keyboard to itself. */
    if (!ex || (focus && gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER)))
        return FALSE;
    if (focus && (GTK_IS_TEXT(focus) || GTK_IS_TEXT_VIEW(focus)) && is_for_text(key, state))
        return FALSE;
    return explorer_key(ex, key, state, early != NULL);
}

static gboolean any_input(GtkEventControllerLegacy *c, GdkEvent *e, gpointer data)
{
    /* Losing the focus is an event, too, as when the screen is locked. */
    switch (gdk_event_get_event_type(e)) {
    case GDK_KEY_PRESS: case GDK_BUTTON_PRESS: case GDK_TOUCH_BEGIN: case GDK_SCROLL:
        guard_input();
        break;
    case GDK_MOTION_NOTIFY:
        guard_activity();
        break;
    default:
        break;
    }
    return GDK_EVENT_PROPAGATE;
}

static void state_changed(GObject *w, GParamSpec *p, gpointer data)
{
    arrange();
}

void main_window_new(GtkApplication *app)
{
    window = GTK_WINDOW(gtk_application_window_new(app));
    GtkWidget *overlay = gtk_overlay_new(), *box = hbox(0), *bar = hbox(0);
    gtk_window_set_title(window, "TuxFS");
    gtk_window_set_icon_name(window, TUXFS_APP_ID);
    gtk_window_set_default_size(window, settings.width, settings.height);
    if (settings.maximized)
        gtk_window_maximize(window);
    gtk_widget_add_css_class(GTK_WIDGET(window), "tuxfs");
    /* The header bars are part of the content; this one is a placeholder. */
    gtk_widget_set_visible(bar, FALSE);
    gtk_window_set_titlebar(window, bar);

    /* The headers in both parts depend on what is visible of them. */
    sidebar = vbox(0);
    content = vbox(0);
    roomy = g_object_ref_sink(gtk_label_new(NULL));
    gtk_widget_set_visible(roomy,
                           settings.maximized || settings.width >= scaled(SMALL));
    activity = vbox(0);
    gtk_widget_set_margin_bottom(activity, 6);
    stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(stack),
                                  GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(stack), 140);
    gtk_stack_set_hhomogeneous(GTK_STACK(stack), FALSE);
    gtk_stack_add_named(GTK_STACK(stack), welcome_page(), "welcome");
    gtk_widget_set_hexpand(stack, TRUE);
    gtk_widget_set_vexpand(stack, TRUE);
    gtk_box_append(GTK_BOX(content), stack);
    sidebar_fill(sidebar);
    box_add(box, sidebar, content, NULL);
    gtk_widget_set_layout_manager(
        box, gtk_custom_layout_new(NULL, parts_measure, parts_allocate));
    gtk_widget_set_overflow(box, GTK_OVERFLOW_HIDDEN);
    narrow = !settings.maximized && settings.width < scaled(NARROW);
    arrange();

    toast_label = gtk_label_new(NULL);
    gtk_label_set_wrap(GTK_LABEL(toast_label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(toast_label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(toast_label), 64);
    gtk_label_set_justify(GTK_LABEL(toast_label), GTK_JUSTIFY_CENTER);
    gtk_widget_add_css_class(toast_label, "toast");
    toast_box = gtk_revealer_new();
    gtk_revealer_set_child(GTK_REVEALER(toast_box), toast_label);
    gtk_revealer_set_transition_type(GTK_REVEALER(toast_box),
                                     GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_widget_set_halign(toast_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(toast_box, GTK_ALIGN_END);
    gtk_widget_set_can_target(toast_box, FALSE);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), box);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), toast_box);
    gtk_window_set_child(window, overlay);

    GtkEventController *input = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(input, GTK_PHASE_CAPTURE);
    g_signal_connect(input, "event", G_CALLBACK(any_input), NULL);
    gtk_widget_add_controller(GTK_WIDGET(window), input);
    for (int early = 0; early < 2; early++) {
        GtkEventController *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(
            keys, early ? GTK_PHASE_CAPTURE : GTK_PHASE_BUBBLE);
        g_signal_connect(keys, "key-pressed", G_CALLBACK(window_key),
                         GINT_TO_POINTER(early));
        gtk_widget_add_controller(GTK_WIDGET(window), keys);
    }
    g_signal_connect(window, "realize", G_CALLBACK(realized), NULL);
    window_with_icon(GTK_WIDGET(window));
    g_signal_connect(window, "close-request", G_CALLBACK(close_request), NULL);
    g_signal_connect(window, "notify::fullscreened", G_CALLBACK(state_changed),
                     NULL);
    g_signal_connect(vaults(), "items-changed", G_CALLBACK(list_changed), NULL);
}
