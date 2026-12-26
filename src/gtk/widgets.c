/* TuxFS - small building blocks for the interface.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <math.h>
#include <string.h>

#include "ui.h"
#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif

int scaled(int px)
{
    g_autofree char *font = NULL;
    int dpi = -1;
    double points = 11;
    g_object_get(gtk_settings_get_default(), "gtk-xft-dpi", &dpi, "gtk-font-name", &font,
                 NULL);
    PangoFontDescription *d = font ? pango_font_description_from_string(font) : NULL;
    if (d && pango_font_description_get_size(d) > 0 &&
        !pango_font_description_get_size_is_absolute(d))
        points = (double)pango_font_description_get_size(d) / PANGO_SCALE;
    if (d)
        pango_font_description_free(d);
    double factor = points / 11 * (dpi > 0 ? dpi / 1024.0 / 96 : 1);
    return (int)(px * CLAMP(factor, 1, 2.5));
}

int dialog_max_height(void)
{
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(main_window()));
    GdkMonitor *m = s ? gdk_display_get_monitor_at_surface(gdk_display_get_default(), s)
                      : NULL;
    GdkRectangle r = {0, 0, 1024, 768};
    if (m)
        gdk_monitor_get_geometry(m, &r);
    return MAX(r.height - 80, 320);         /* panels of the desktop need some, too */
}

void name_widget(GtkWidget *w, const char *name)
{
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   name, -1);
}

#ifdef GDK_WINDOWING_WAYLAND
/* GTK takes the name of the program when it makes the window, which can be too little. */
static void window_mapped(GtkWidget *w, gpointer data)
{
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(w));
    g_autoptr(GBytes) png = g_resources_lookup_data(
        "/org/tuxfs/TuxFS/icons/128x128/apps/org.tuxfs.TuxFS.png", 0, NULL);
    gsize len;
    const void *data_of = png ? g_bytes_get_data(png, &len) : NULL;
    if (data_of && GDK_IS_WAYLAND_TOPLEVEL(s))
        gdk_wayland_toplevel_set_application_id(GDK_WAYLAND_TOPLEVEL(s),
                                                app_window_id(data_of, len));
}
#endif

void window_with_icon(GtkWidget *window)
{
#ifdef GDK_WINDOWING_WAYLAND
    g_signal_connect_after(window, "map", G_CALLBACK(window_mapped), NULL);
#endif
}

/* Icons only decorate: whatever they are on has a name. */
GtkWidget *icon_new(const char *name, int size)
{
    return g_object_new(GTK_TYPE_IMAGE, "icon-name", name, "pixel-size", size,
                        "accessible-role", GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
}

GtkWidget *icon_button(const char *icon, const char *tooltip, const char *action)
{
    GtkWidget *b = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(b), icon_new(icon, 16));
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_add_css_class(b, "icon");
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(b, tooltip);
    name_widget(b, tooltip);
    if (action)
        gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
    return b;
}

GtkWidget *text_button(const char *label, const char *css_class)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    if (css_class)
        gtk_widget_add_css_class(b, css_class);
    return b;
}

/* The whole text, if it had to be shortened. */
static gboolean cut_tooltip(GtkWidget *w, int x, int y, gboolean keyboard,
                            GtkTooltip *tip, gpointer data)
{
    if (!pango_layout_is_ellipsized(gtk_label_get_layout(GTK_LABEL(w))))
        return FALSE;
    gtk_tooltip_set_text(tip, gtk_label_get_text(GTK_LABEL(w)));
    return TRUE;
}

GtkWidget *label_new(const char *text, const char *css_class)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_widget_set_has_tooltip(l, TRUE);
    g_signal_connect(l, "query-tooltip", G_CALLBACK(cut_tooltip), NULL);
    if (css_class)
        gtk_widget_add_css_class(l, css_class);
    return l;
}

GtkWidget *wrapped_label(const char *text, const char *css_class)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 52);
    if (css_class)
        gtk_widget_add_css_class(l, css_class);
    return l;
}

GtkWidget *hbox(int spacing)
{
    return gtk_box_new(GTK_ORIENTATION_HORIZONTAL, spacing);
}

GtkWidget *vbox(int spacing)
{
    return gtk_box_new(GTK_ORIENTATION_VERTICAL, spacing);
}

static void release_later(gpointer drag)
{
    g_timeout_add_once(1000, (GSourceOnceFunc)g_object_unref, drag);
}

/* After a quick double click, every GTK up to 4.22 writes into the drag source up to 0.1 s
 * later, whether that still exists or not. A row that such a click makes disappear, as
 * another folder is shown, takes its drag source with it. So this has to live longer. */
GtkDragSource *drag_source_add(GtkWidget *w, GdkDragAction actions)
{
    GtkDragSource *drag = gtk_drag_source_new();
    gtk_drag_source_set_actions(drag, actions);
    g_object_set_data_full(G_OBJECT(w), "drag-source", g_object_ref(drag), release_later);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(drag));
    return drag;
}

void box_add(GtkWidget *box, ...)
{
    va_list ap;
    GtkWidget *w;
    va_start(ap, box);
    while ((w = va_arg(ap, GtkWidget *)))
        gtk_box_append(GTK_BOX(box), w);
    va_end(ap);
}

/* The buttons of the window that belong on this side; there may be none. */
static GtkWidget *controls_new(GtkPackType side)
{
    GtkWidget *w = gtk_window_controls_new(side);
    /* Not just empty: hidden, or the bar keeps a gap for them. */
    g_object_bind_property(w, "empty", w, "visible",
                           G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN);
    /* From 4.18 on, the buttons would fill the height. */
    gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
    return w;
}

GtkWidget *header_new(HeaderKind kind)
{
    GtkWidget *h = gtk_header_bar_new(), *start = hbox(4), *end = hbox(4);
    gtk_header_bar_set_show_title_buttons(GTK_HEADER_BAR(h), FALSE);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(h), label_new("", NULL));
    gtk_box_append(GTK_BOX(start), controls_new(GTK_PACK_START));
    gtk_box_append(GTK_BOX(end), controls_new(GTK_PACK_END));
    if (kind == HEADER_LIST)
        main_window_stand_in(end, true);
    if (kind == HEADER_PAGE) {
        gtk_box_append(GTK_BOX(start), list_button());
        main_window_stand_in(start, false);
    }
    gtk_header_bar_pack_start(GTK_HEADER_BAR(h), start);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(h), end);
    return h;
}

GtkWidget *toolbar_new(GtkWidget *first, GtkWidget *middle, GtkWidget **end)
{
    GtkWidget *handle = gtk_window_handle_new(), *box = hbox(0);
    GtkWidget *start = controls_new(GTK_PACK_START), *stand_in = hbox(0);
    *end = hbox(2);
    gtk_box_append(GTK_BOX(stand_in), start);
    main_window_stand_in(stand_in, false);
    gtk_widget_set_hexpand(middle, TRUE);
    gtk_widget_add_css_class(box, "toolbar");
    box_add(box, stand_in, first, middle, *end, controls_new(GTK_PACK_END), NULL);
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), box);
    return handle;
}

static GFile *last_place;

GtkFileDialog *file_dialog_new(const char *title, const char *accept)
{
    GtkFileDialog *d = gtk_file_dialog_new();
    g_autoptr(GFile) home = g_file_new_for_path(g_get_home_dir());
    gtk_file_dialog_set_title(d, title);
    if (accept)
        gtk_file_dialog_set_accept_label(d, accept);
    gtk_file_dialog_set_initial_folder(d, last_place ? last_place : home);
    return d;
}

void file_dialog_led_to(GFile *chosen, bool next_to_it)
{
    GFile *place = next_to_it ? g_file_get_parent(chosen) : g_object_ref(chosen);
    if (!place)
        return;                     /* the root folder is in no other */
    g_set_object(&last_place, place);
    g_object_unref(place);
}

void menu_add(GMenu *m, const char *label, const char *action, const char *accel)
{
    GMenuItem *i = g_menu_item_new(label, action);
    if (accel)
        g_menu_item_set_attribute(i, "accel", "s", accel);
    g_menu_append_item(m, i);
    g_object_unref(i);
}

void menu_section(GMenu *m, GMenu *section)
{
    if (g_menu_model_get_n_items(G_MENU_MODEL(section)))
        g_menu_append_section(m, NULL, G_MENU_MODEL(section));
    g_object_unref(section);
}

void menu_add_general(GMenu *m)
{
    GMenu *a = g_menu_new();
    menu_add(a, "Settings…", "app.prefs", "<Control>comma");
    menu_add(a, "Keyboard shortcuts", "app.keys", "F1");
    menu_section(m, a);
}

GtkWidget *menu_button(const char *icon, const char *tooltip, GMenuModel *menu)
{
    GtkWidget *b = gtk_menu_button_new();
    gtk_menu_button_set_child(GTK_MENU_BUTTON(b), icon_new(icon, 16));
    if (menu)
        gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(b), menu);
    gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(b), FALSE);
    gtk_widget_add_css_class(b, "icon");
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(b, tooltip);
    name_widget(b, tooltip);
    return b;
}

typedef struct {
    MenuFunc func;
    gpointer data;
} LiveMenu;

static void live_menu_popup(GtkMenuButton *b, gpointer data)
{
    LiveMenu *m = data;
    g_autoptr(GMenuModel) menu = m->func(m->data);
    gtk_menu_button_set_menu_model(b, menu);
}

GtkWidget *live_menu_button(const char *icon, const char *tooltip, MenuFunc func,
                            gpointer data)
{
    GtkWidget *b = menu_button(icon, tooltip, NULL);
    LiveMenu *m = g_new(LiveMenu, 1);
    *m = (LiveMenu){func, data};
    gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(b), live_menu_popup, m,
                                          g_free);
    return b;
}

GtkWidget *row_new(const char *title, const char *subtitle, GtkWidget *control)
{
    GtkWidget *row = hbox(16), *text = vbox(2);
    gtk_widget_add_css_class(row, "row");
    GtkWidget *t = wrapped_label(title, NULL);
    gtk_box_append(GTK_BOX(text), t);
    if (subtitle)
        gtk_box_append(GTK_BOX(text), wrapped_label(subtitle, "caption"));
    gtk_widget_set_hexpand(text, TRUE);
    gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(control),
                                   GTK_ACCESSIBLE_RELATION_LABELLED_BY, t, NULL,
                                   -1);
    box_add(row, text, control, NULL);
    return row;
}

GtkWidget *card_new(void)
{
    GtkWidget *b = vbox(0);
    gtk_widget_add_css_class(b, "card");
    return b;
}

/* ---- dialogs ------------------------------------------------------------------ */

typedef struct {
    GtkWindow *win;
    gconstpointer owner;            /* only to compare */
    GtkWidget *extra, *buttons;
    DialogFunc func;
    gpointer   data;
    int        response;
} Dialog;

static GList *open_dialogs;

static void dialog_done(Dialog *d)
{
    GtkWindow *win = d->win;
    if (!win)
        return;
    d->win = NULL;
    open_dialogs = g_list_remove(open_dialogs, d);
    if (d->func)
        d->func(d->response, d->extra, d->data);
    gtk_window_set_focus(win, NULL);
    gtk_window_destroy(win);
}

void dialogs_dismiss(gconstpointer owner)
{
    for (GList *l = open_dialogs, *next; l; l = next) {
        Dialog *d = l->data;
        next = l->next;
        if (d->owner == owner) {
            d->response = -1;
            dialog_done(d);
        }
    }
}

static gboolean dialog_closed(GtkWindow *win, gpointer data)
{
    dialog_done(data);
    return TRUE;
}

static void dialog_button(GtkButton *b, gpointer data)
{
    Dialog *d = data;
    d->response = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "response"));
    dialog_done(d);
}

static gboolean dialog_escape(GtkWidget *w, GVariant *args, gpointer data)
{
    dialog_done(data);
    return TRUE;
}

GtkWindow *dialog_show(GtkWidget *parent, const char *title, const char *body,
                       GtkWidget *extra, const char *const *labels,
                       DialogStyle style, DialogFunc func, gpointer data)
{
    Dialog *d = g_new0(Dialog, 1);
    GtkWidget *win = gtk_window_new(), *box = vbox(14), *buttons = hbox(8);
    GtkWidget *standard = NULL;
    GtkRoot *root = parent ? gtk_widget_get_root(parent) : NULL;
    int n = (int)g_strv_length((char **)labels);
    d->win = GTK_WINDOW(win);
    d->buttons = buttons;
    d->owner = parent;
    d->extra = extra;
    d->func = func;
    d->data = data;
    d->response = -1;
    g_object_set_data_full(G_OBJECT(win), "dialog", d, g_free);
    window_with_icon(win);
    gtk_widget_add_css_class(win, "tuxfs");
    gtk_widget_add_css_class(win, "dialog");
    gtk_window_set_modal(d->win, TRUE);
    gtk_window_set_resizable(d->win, FALSE);
    gtk_window_set_transient_for(d->win, GTK_IS_WINDOW(root) ? GTK_WINDOW(root)
                                                             : main_window());
    /* No title bar: the title is part of the content. The system's title is shown in
     * lists of windows and to other programs, so it must not name files. */
    gtk_window_set_title(d->win, "TuxFS");
    gtk_accessible_update_property(GTK_ACCESSIBLE(win), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   title, -1);
    GtkWidget *bar = hbox(0);
    gtk_widget_set_visible(bar, FALSE);
    gtk_window_set_titlebar(d->win, bar);

    gtk_widget_add_css_class(box, "dialog-content");
    gtk_box_append(GTK_BOX(box), wrapped_label(title, "title-3"));
    if (body)
        gtk_box_append(GTK_BOX(box), wrapped_label(body, "dim"));
    if (extra)
        gtk_box_append(GTK_BOX(box), extra);
    gtk_widget_add_css_class(buttons, "buttons");
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    for (int i = 0; i < n; i++) {
        bool last = i == n - 1;
        GtkWidget *b = text_button(labels[i], !last ? NULL
                                              : style == DIALOG_DESTRUCTIVE
                                                  ? "destructive"
                                                  : "suggested");
        g_object_set_data(G_OBJECT(b), "response", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked", G_CALLBACK(dialog_button), d);
        gtk_box_append(GTK_BOX(buttons), b);
        /* Return must not destroy anything. */
        if (style == DIALOG_DESTRUCTIVE ? i == 0 : last)
            standard = b;
    }
    gtk_box_append(GTK_BOX(box), buttons);
    GtkWidget *handle = gtk_window_handle_new();
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), box);
    gtk_window_set_child(d->win, handle);
    gtk_window_set_default_widget(d->win, standard);
    gtk_window_set_focus(d->win, standard);

    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(
        GTK_SHORTCUT_CONTROLLER(keys),
        gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0),
                         gtk_callback_action_new(dialog_escape, d, NULL)));
    gtk_widget_add_controller(win, keys);
    g_signal_connect(win, "close-request", G_CALLBACK(dialog_closed), d);
    open_dialogs = g_list_prepend(open_dialogs, d);
    gtk_window_present(d->win);
    return d->win;
}

void dialog_set_default(GtkWindow *dialog, int response)
{
    Dialog *d = g_object_get_data(G_OBJECT(dialog), "dialog");
    GtkWidget *b = gtk_widget_get_first_child(d->buttons);
    while (b && response-- > 0)
        b = gtk_widget_get_next_sibling(b);
    if (b) {
        gtk_window_set_default_widget(dialog, b);
        gtk_window_set_focus(dialog, b);
    }
}

void dialog_set_owner(GtkWindow *dialog, gconstpointer owner)
{
    ((Dialog *)g_object_get_data(G_OBJECT(dialog), "dialog"))->owner = owner;
}

/* A text of any length. */
static GtkWidget *lines_new(const char *text, const char *title)
{
    GtkWidget *l = wrapped_label(text, "caption"), *scroll = gtk_scrolled_window_new();
    gtk_label_set_selectable(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 60);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), l);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),
                                               title ? 160 : 260);
    if (!title)
        return scroll;
    GtkWidget *more = gtk_expander_new(title);
    gtk_expander_set_child(GTK_EXPANDER(more), scroll);
    return more;
}

typedef struct {
    AnswerFunc func;
    gpointer   data;
    GtkWidget *checks[2];
} Asked;

static void answered(int response, GtkWidget *extra, gpointer data)
{
    Asked *a = data;
    unsigned checked = 0;
    for (unsigned i = 0; i < G_N_ELEMENTS(a->checks); i++)
        if (a->checks[i] && gtk_check_button_get_active(GTK_CHECK_BUTTON(a->checks[i])))
            checked |= 1u << i;
    if (a->func)
        a->func(response, checked, a->data);
    g_free(a);
}

gpointer front_ask(const Question *q, AnswerFunc func, gpointer data)
{
    Asked *a = g_new0(Asked, 1);
    GtkWidget *extra = q->checks[0] || q->lines ? vbox(10) : NULL;
    a->func = func;
    a->data = data;
    for (unsigned i = 0; i < G_N_ELEMENTS(q->checks) && q->checks[i]; i++) {
        a->checks[i] = gtk_check_button_new_with_label(q->checks[i]);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(a->checks[i]), q->checked >> i & 1);
        gtk_box_append(GTK_BOX(extra), a->checks[i]);
    }
    if (q->lines)
        gtk_box_append(GTK_BOX(extra), lines_new(q->lines, q->lines_title));
    GtkWindow *w = dialog_show(NULL, q->title, q->body, extra, q->labels,
                               q->destructive ? DIALOG_DESTRUCTIVE : DIALOG_NORMAL,
                               answered, a);
    if (q->standard)
        dialog_set_default(w, q->standard);
    if (q->about)
        dialog_set_owner(w, q->about);
    return w;
}

void front_withdraw(gpointer question)
{
    gtk_window_close(question);
}

typedef struct {
    PromptFunc func;
    gpointer   data;
} Prompt;

static void prompt_done(int response, GtkWidget *extra, gpointer data)
{
    Prompt *p = data;
    g_autofree char *text = g_strdup(gtk_editable_get_text(GTK_EDITABLE(extra)));
    p->func(response == 1 ? text : NULL, p->data);
    g_free(p);
}

void prompt_show(GtkWidget *parent, const char *title, const char *initial,
                 int select, const char *ok, PromptFunc func, gpointer data)
{
    const char *labels[] = {"Cancel", ok, NULL};
    GtkWidget *entry = gtk_entry_new();
    Prompt *p = g_new(Prompt, 1);
    *p = (Prompt){func, data};
    gtk_editable_set_text(GTK_EDITABLE(entry), initial ? initial : "");
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_widget_set_size_request(entry, scaled(340), -1);
    name_widget(entry, title);
    GtkWindow *win = dialog_show(parent, title, NULL, entry, labels,
                                 DIALOG_NORMAL, prompt_done, p);
    gtk_window_set_focus(win, entry);
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, select);
}

/* ---- the clipboard ------------------------------------------------------------------ */

static GdkContentProvider *copied;  /* what was put there last */
static gconstpointer copied_from;
static guint copied_timer;

static GdkClipboard *clipboard(void)
{
    return gdk_display_get_clipboard(gdk_display_get_default());
}

static gboolean copied_expired(gpointer data)
{
    copied_timer = 0;
    clipboard_forget(copied_from);
    return G_SOURCE_REMOVE;
}

void clipboard_set_secret(const char *text, gconstpointer owner, guint seconds)
{
    /* Some clipboard managers keep no copy of what comes with this. KDE's wants to read
     * "secret" from it, which GTK does not hand over for a type without a slash. */
    g_autoptr(GBytes) hint = g_bytes_new_static("secret", 6);
    GdkContentProvider *parts[] = {
        gdk_content_provider_new_typed(G_TYPE_STRING, text),
        gdk_content_provider_new_for_bytes("x-kde-passwordManagerHint", hint)};
    g_set_object(&copied, NULL);
    g_clear_handle_id(&copied_timer, g_source_remove);
    copied = gdk_content_provider_new_union(parts, G_N_ELEMENTS(parts));
    copied_from = owner;
    gdk_clipboard_set_content(clipboard(), copied);
    if (seconds)
        copied_timer = g_timeout_add_seconds(seconds, copied_expired, NULL);
}

void clipboard_forget(gconstpointer owner)
{
    if (!copied || owner != copied_from)
        return;
    /* Unless something else was copied since. */
    if (gdk_clipboard_get_content(clipboard()) == copied)
        gdk_clipboard_set_content(clipboard(), NULL);
    g_clear_object(&copied);
    g_clear_handle_id(&copied_timer, g_source_remove);
    copied_from = NULL;
}

/* ---- finding text ---------------------------------------------------------------------- */

struct FindBar {
    GtkWidget *bar, *entry, *found;
    FindFunc   func;
    gpointer   data;
};

void find_bar_step(FindBar *b, int step)
{
    b->func(gtk_editable_get_text(GTK_EDITABLE(b->entry)), step, b->data);
}

static void find_changed(GtkWidget *w, gpointer data)
{
    find_bar_step(data, 0);
}

static void find_next(GtkWidget *w, gpointer data)
{
    find_bar_step(data, 1);
}

static void find_previous(GtkWidget *w, gpointer data)
{
    find_bar_step(data, -1);
}

static void find_closed(GtkWidget *w, gpointer data)
{
    /* The viewer knows where the keyboard goes: this is what its key does, too. */
    FindBar *b = data;
    b->func(NULL, 0, b->data);
}

GtkWidget *find_bar_widget(FindBar *b)
{
    return b->bar;
}

bool find_bar_is_open(FindBar *b)
{
    return gtk_widget_get_visible(b->bar);
}

void find_bar_open(FindBar *b)
{
    gtk_widget_set_visible(b->bar, TRUE);
    gtk_widget_grab_focus(b->entry);
}

void find_bar_close(FindBar *b, GtkWidget *w)
{
    gtk_widget_set_visible(b->bar, FALSE);
    gtk_widget_grab_focus(w);
}

void find_bar_say(FindBar *b, const char *text)
{
    gtk_label_set_text(GTK_LABEL(b->found), text);
}

FindBar *find_bar_new(const char *hint, FindFunc func, gpointer data)
{
    FindBar *b = g_new0(FindBar, 1);
    GtkWidget *up = icon_button(ICON("up"), "Previous (Shift+F3)", NULL);
    GtkWidget *down = icon_button(ICON("down"), "Next (F3)", NULL);
    GtkWidget *close = icon_button(ICON("close"), "Close", NULL);
    b->func = func;
    b->data = data;
    b->bar = hbox(6);
    b->entry = gtk_search_entry_new();
    b->found = label_new("", "caption");
    g_object_set(b->entry, "placeholder-text", hint, NULL);
    name_widget(b->entry, hint);
    gtk_widget_set_hexpand(b->entry, TRUE);
    gtk_widget_add_css_class(b->found, "numeric");
    g_signal_connect(b->entry, "changed", G_CALLBACK(find_changed), b);
    g_signal_connect(b->entry, "activate", G_CALLBACK(find_next), b);
    g_signal_connect(b->entry, "next-match", G_CALLBACK(find_next), b);
    g_signal_connect(b->entry, "previous-match", G_CALLBACK(find_previous), b);
    g_signal_connect(b->entry, "stop-search", G_CALLBACK(find_closed), b);
    g_signal_connect(up, "clicked", G_CALLBACK(find_previous), b);
    g_signal_connect(down, "clicked", G_CALLBACK(find_next), b);
    g_signal_connect(close, "clicked", G_CALLBACK(find_closed), b);
    gtk_widget_add_css_class(b->bar, "searchbar");
    box_add(b->bar, b->entry, b->found, up, down, close, NULL);
    gtk_widget_set_visible(b->bar, FALSE);
    g_object_set_data_full(G_OBJECT(b->bar), "find-bar", b, g_free);
    return b;
}

/* ---- controls on top of a picture or a film ------------------------------------------- */

GtkWidget *viewer_button(const char *icon, const char *tooltip)
{
    GtkWidget *b = icon_button(icon, tooltip, NULL);
    /* The space bar means something else there, unless the keyboard went to a button. */
    gtk_widget_set_focus_on_click(b, FALSE);
    return b;
}

bool is_button_key(guint key, GdkModifierType state)
{
    GtkWidget *focus = gtk_window_get_focus(main_window());
    return !state && focus && GTK_IS_BUTTON(focus) &&
           (key == GDK_KEY_space || key == GDK_KEY_Return || key == GDK_KEY_KP_Enter);
}

struct Osd {
    GtkOverlay *overlay;
    GPtrArray  *parts;              /* GtkRevealer */
    guint       delay, timer;
    bool        hiding, shown;
    double      x, y;
    GtkEventController *motion;
};

static void osd_reveal(Osd *o, bool shown)
{
    if (o->shown == shown)
        return;
    o->shown = shown;
    for (guint i = 0; i < o->parts->len; i++) {
        gtk_revealer_set_reveal_child(o->parts->pdata[i], shown);
        gtk_widget_set_can_target(o->parts->pdata[i], shown);
    }
    if (shown)
        gtk_widget_set_cursor(GTK_WIDGET(o->overlay), NULL);
    else
        gtk_widget_set_cursor_from_name(GTK_WIDGET(o->overlay), "none");
}

/* What the pointer rests on. There may have been no event since it was put there,
 * so look where it is. */
static GtkWidget *widget_under_pointer(GtkWidget *w)
{
    GtkNative *native = gtk_widget_get_native(w);
    GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
    GdkSeat *seat = gdk_display_get_default_seat(gtk_widget_get_display(w));
    double x, y, dx, dy;
    graphene_point_t p;
    if (!surface || !seat ||
        !gdk_surface_get_device_position(surface, gdk_seat_get_pointer(seat), &x, &y,
                                         NULL))
        return NULL;
    gtk_native_get_surface_transform(native, &dx, &dy);
    p = GRAPHENE_POINT_INIT((float)(x - dx), (float)(y - dy));
    return gtk_widget_compute_point(GTK_WIDGET(native), w, &p, &p)
               ? gtk_widget_pick(w, p.x, p.y, GTK_PICK_DEFAULT) : NULL;
}

static gboolean osd_timeout(gpointer data)
{
    Osd *o = data;
    /* Not under the pointer, and not while a menu is open. */
    GtkWidget *over = widget_under_pointer(GTK_WIDGET(o->overlay));
    GtkWidget *focus = gtk_window_get_focus(main_window());
    if (focus && gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER))
        return G_SOURCE_CONTINUE;
    if (!gtk_window_get_focus_visible(main_window()))
        focus = NULL;               /* somebody who uses the keyboard to press buttons */
    for (guint i = 0; i < o->parts->len; i++)
        if ((over && gtk_widget_is_ancestor(over, o->parts->pdata[i])) ||
            (focus && gtk_widget_is_ancestor(focus, o->parts->pdata[i])))
            return G_SOURCE_CONTINUE;
    o->timer = 0;
    osd_reveal(o, false);
    return G_SOURCE_REMOVE;
}

void osd_wake(Osd *o)
{
    osd_reveal(o, true);
    g_clear_handle_id(&o->timer, g_source_remove);
    if (o->hiding)
        o->timer = g_timeout_add_seconds(o->delay, osd_timeout, o);
}

static void osd_motion(GtkEventControllerMotion *c, double x, double y, gpointer data)
{
    Osd *o = data;
    if (fabs(x - o->x) + fabs(y - o->y) < 2)
        return;                     /* sent when something moves below it */
    o->x = x;
    o->y = y;
    osd_wake(o);
}

Osd *osd_new(GtkOverlay *overlay, guint seconds)
{
    Osd *o = g_new0(Osd, 1);
    o->overlay = overlay;
    o->delay = seconds;
    o->shown = true;
    o->parts = g_ptr_array_new();
    o->motion = gtk_event_controller_motion_new();
    gtk_event_controller_set_propagation_phase(o->motion, GTK_PHASE_CAPTURE);
    g_signal_connect(o->motion, "motion", G_CALLBACK(osd_motion), o);
    gtk_widget_add_controller(GTK_WIDGET(overlay), o->motion);
    return o;
}

void osd_add(Osd *o, GtkWidget *part, GtkAlign halign, GtkAlign valign)
{
    GtkWidget *r = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(r),
                                     GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_revealer_set_child(GTK_REVEALER(r), part);
    gtk_revealer_set_reveal_child(GTK_REVEALER(r), TRUE);
    gtk_widget_set_halign(r, halign);
    gtk_widget_set_valign(r, valign);
    gtk_overlay_add_overlay(o->overlay, r);
    g_ptr_array_add(o->parts, r);
}

void osd_set_hiding(Osd *o, bool hiding)
{
    o->hiding = hiding;
    osd_wake(o);
}

void osd_free(Osd *o)
{
    g_clear_handle_id(&o->timer, g_source_remove);
    gtk_widget_remove_controller(GTK_WIDGET(o->overlay), o->motion);
    g_ptr_array_unref(o->parts);
    g_free(o);
}
