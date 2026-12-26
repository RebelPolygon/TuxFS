/* TuxFS - the settings window.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "app/play.h"
#include "ui.h"

static GtkWindow *win;
static GPtrArray *switches;         /* those of win, with their setting as data */
static GtkDropDown *idle, *look;    /* others in win */
static GtkLabel *look_note;
static GtkWidget *closing;          /* the row with the switch for closing */

static const int idle_choices[] = {0, 1, 2, 5, 10, 15, 30, 60, 120, 240};

/* The number of the longest one that is not longer than what is set. */
static guint idle_choice(void)
{
    guint found = 0;
    for (guint i = 0; i < G_N_ELEMENTS(idle_choices); i++)
        if (settings.idle_minutes >= idle_choices[i])
            found = i;
    return found;
}

/* Menus and buttons depend on some settings. */
static void applied(void)
{
    settings_save();
    settings_tell();
}

static void switched(GtkSwitch *s, GParamSpec *p, gpointer data)
{
    if (*(bool *)data == gtk_switch_get_active(s))
        return;
    *(bool *)data = gtk_switch_get_active(s);
    if (data == &settings.close_to_tray && settings.close_to_tray && !settings.tray)
        settings.tray = TRAY_PANEL;     /* one does not go without the other */
    applied();
}

void prefs_refresh(void)
{
    for (guint i = 0; win && i < switches->len; i++) {
        const bool *setting = g_object_get_data(switches->pdata[i], "setting");
        gtk_switch_set_active(GTK_SWITCH(switches->pdata[i]), *setting);
    }
    if (win) {
        gtk_drop_down_set_selected(idle, idle_choice());
        gtk_drop_down_set_selected(look, (guint)settings.tray);
        gtk_label_set_text(look_note, tray_about());
        gtk_widget_set_sensitive(closing, tray_has_place());
    }
}

static void add_switch(GtkWidget *card, const char *title, const char *text,
                       bool *value)
{
    GtkWidget *s = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(s), *value);
    g_object_set_data(G_OBJECT(s), "setting", value);
    g_ptr_array_add(switches, s);
    g_signal_connect(s, "notify::active", G_CALLBACK(switched), value);
    gtk_box_append(GTK_BOX(card), row_new(title, text, s));
}

static void autostart_switched(GtkSwitch *s, GParamSpec *p, gpointer data)
{
    g_autoptr(GError) e = NULL;
    bool on = gtk_switch_get_active(s);
    if (on == autostart_get() || autostart_set(on, &e))
        return;
    toast("That did not work: %s", e->message);
    gtk_switch_set_active(s, !on);
}

static void launcher_switched(GtkSwitch *s, GParamSpec *p, gpointer data)
{
    g_autoptr(GError) e = NULL;
    bool on = gtk_switch_get_active(s);
    if (on == launcher_get() || launcher_set(on, &e))
        return;
    toast("That did not work: %s", e->message);
    gtk_switch_set_active(s, !on);
}

static GtkWidget *section(GtkWidget *page, const char *title)
{
    GtkWidget *card = card_new(), *l = label_new(title, "section");
    gtk_widget_set_margin_top(l, 8);
    box_add(page, l, card, NULL);
    return card;
}

/* ---- appearance ------------------------------------------------------------------ */

static void theme_chosen(GtkDropDown *d, GParamSpec *p, gpointer data)
{
    settings.theme = (int)gtk_drop_down_get_selected(d);
    settings_save();
    theme_apply();
}

static void accent_chosen(GtkToggleButton *b, gpointer data)
{
    if (!gtk_toggle_button_get_active(b))
        return;
    settings.accent = GPOINTER_TO_INT(data);
    settings_save();
    theme_apply();
}

static GtkWidget *accent_chooser(void)
{
    GtkWidget *box = hbox(6), *first = NULL;
    for (int i = 0; accent_names[i]; i++) {
        GtkWidget *b = gtk_toggle_button_new();
        g_autofree char *name = g_ascii_strdown(accent_names[i], -1);
        g_autofree char *css = g_strconcat("a-", name, NULL);
        gtk_widget_add_css_class(b, "swatch");
        gtk_widget_add_css_class(b, css);
        gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(b, accent_names[i]);
        name_widget(b, accent_names[i]);
        if (first)
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(b), GTK_TOGGLE_BUTTON(first));
        else
            first = b;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), i == settings.accent);
        g_signal_connect(b, "toggled", G_CALLBACK(accent_chosen), GINT_TO_POINTER(i));
        gtk_box_append(GTK_BOX(box), b);
    }
    return box;
}

/* ---- locking ---------------------------------------------------------------------- */

static void idle_chosen(GtkDropDown *d, GParamSpec *p, gpointer data)
{
    guint i = gtk_drop_down_get_selected(d);
    if (i == idle_choice() || i >= G_N_ELEMENTS(idle_choices))
        return;
    settings.idle_minutes = idle_choices[i];
    settings_save();
}

static GtkWidget *idle_chooser(void)
{
    static const char *const names[] = {
        "Never", "1 minute", "2 minutes", "5 minutes", "10 minutes",
        "15 minutes", "30 minutes", "1 hour", "2 hours", "4 hours", NULL};
    GtkWidget *d = gtk_drop_down_new_from_strings(names);
    idle = GTK_DROP_DOWN(d);
    gtk_drop_down_set_selected(idle, idle_choice());
    g_signal_connect(d, "notify::selected", G_CALLBACK(idle_chosen), NULL);
    return d;
}

/* ---- the icon in the system tray -------------------------------------------------------- */

static void look_chosen(GtkDropDown *d, GParamSpec *p, gpointer data)
{
    const int i = (int)gtk_drop_down_get_selected(d);
    if (i == settings.tray)
        return;
    settings.tray = i;
    settings.close_to_tray = settings.close_to_tray && i != TRAY_OFF;
    applied();
}

static void add_tray(GtkWidget *card)
{
    GtkWidget *d = gtk_drop_down_new_from_strings(tray_looks);
    look = GTK_DROP_DOWN(d);
    gtk_drop_down_set_selected(look, (guint)settings.tray);
    gtk_widget_set_size_request(d, scaled(216), -1);    /* or the rows move with the choice */
    GtkWidget *row = row_new("Icon in the system tray", tray_about(), d);
    look_note = GTK_LABEL(gtk_widget_get_last_child(gtk_widget_get_first_child(row)));
    gtk_box_append(GTK_BOX(card), row);
    add_switch(card, "Closing the window minimizes it to the tray",
               "Vaults then stay open until you lock them or quit. Otherwise, closing locks "
               "them all.", &settings.close_to_tray);
    closing = gtk_widget_get_last_child(card);
    gtk_widget_set_sensitive(closing, tray_has_place());
    g_signal_connect(d, "notify::selected", G_CALLBACK(look_chosen), NULL);
}

/* ---- where vaults are mounted --------------------------------------------------------- */

static void show_mount_dir(GtkWidget *button)
{
    g_autofree char *dir =
        *settings.mount_dir
            ? g_strdup(settings.mount_dir)
            : g_build_filename(g_get_home_dir(), "Vaults", NULL);
    g_autofree char *shown = home_relative(dir);
    GtkWidget *l = gtk_label_new(shown);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 26);
    gtk_button_set_child(GTK_BUTTON(button), l);
}

static void mount_dir_chosen(const char *path, gpointer button)
{
    if (path) {
        g_free(settings.mount_dir);
        settings.mount_dir = g_strdup(path);
        settings_save();
        if (win)
            show_mount_dir(button);
    }
    g_object_unref(button);
}

static void mount_dir_clicked(GtkButton *b, gpointer data)
{
    front_choose_folder("Folder for mounted vaults", "Use this folder", mount_dir_chosen,
                        g_object_ref(b));
}

/* ---- the window ------------------------------------------------------------------------ */

static void closed(GtkWidget *w, gpointer data)
{
    win = NULL;
    g_clear_pointer(&switches, g_ptr_array_unref);
}

static gboolean escape(GtkWidget *w, GVariant *args, gpointer data)
{
    gtk_window_close(GTK_WINDOW(w));
    return TRUE;
}

static GtkWidget *about(void)
{
    const char *media = player_unavailable(), *pdf = pdf_unavailable();
    const char *mount = mount_unavailable(), *pictures = pictures_unavailable();
    GtkWidget *card = card_new();
    struct {
        const char *title, *missing, *fine;
    } parts[] = {{"Mounting", mount, "Available"},
                 {"Films and music", media, "Available"},
                 {"PDF files", pdf, "Available"},
                 {"HEIC, AVIF and JPEG XL pictures", pictures, "Available"}};
    for (guint i = 0; i < G_N_ELEMENTS(parts); i++)
        gtk_box_append(GTK_BOX(card),
                       row_new(parts[i].title,
                               parts[i].missing ? parts[i].missing : parts[i].fine,
                               icon_new(parts[i].missing ? ICON("warning")
                                                         : ICON("check"), 16)));
    return card;
}

void front_prefs(void)
{
    prefs_show();
}

void prefs_show(void)
{
    static const char *const themes[] = {"Like the desktop", "Light", "Dark",
                                         "Black", NULL};
    if (win) {
        gtk_window_present(win);
        return;
    }
    win = GTK_WINDOW(gtk_window_new());
    switches = g_ptr_array_new();
    window_with_icon(GTK_WIDGET(win));
    GtkWidget *box = vbox(0), *page = vbox(8), *scroll = gtk_scrolled_window_new();
    GtkWidget *header = header_new(HEADER_ALONE), *card, *w;
    gtk_widget_add_css_class(GTK_WIDGET(win), "tuxfs");
    gtk_window_set_title(win, "Settings");
    gtk_window_set_transient_for(win, main_window());
    gtk_window_set_default_size(win, 560, 680);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(header),
                                    label_new("Settings", "heading"));
    gtk_window_set_titlebar(win, header);
    gtk_widget_set_margin_start(page, 20);
    gtk_widget_set_margin_end(page, 20);
    gtk_widget_set_margin_bottom(page, 24);

    card = section(page, "APPEARANCE");
    w = gtk_drop_down_new_from_strings(themes);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(w), (guint)settings.theme);
    g_signal_connect(w, "notify::selected", G_CALLBACK(theme_chosen), NULL);
    gtk_box_append(GTK_BOX(card), row_new("Theme", NULL, w));
    gtk_box_append(GTK_BOX(card), row_new("Colour", NULL, accent_chooser()));

    card = section(page, "FILES");
    add_switch(card, "Previews of pictures and videos",
               "They are made in memory and never stored.", &settings.thumbnails);
    add_switch(card, "Size and items below the name",
               "The size of a file, or how many items a folder has.",
               &settings.details);
    add_switch(card, "Sizes of folders", "Adds up everything inside.",
               &settings.folder_sizes);
    add_switch(card, "Folders first", NULL, &settings.folders_first);

    card = section(page, "LOCKING");
    gtk_box_append(GTK_BOX(card),
                   row_new("Lock vaults that are not used",
                           "Counts from the last click, key or access to a file.",
                           idle_chooser()));
    add_switch(card, "Lock when the screen is locked", NULL,
               &settings.lock_on_screen_lock);
    add_switch(card, "Lock before the computer sleeps", NULL,
               &settings.lock_on_suspend);
    add_switch(card, "Keep running for mounted vaults",
               "Closing the window then leaves them usable. Otherwise it locks "
               "every vault.", &settings.stay_for_mounted);

    if (autostart_possible()) {
        w = gtk_switch_new();
        gtk_switch_set_active(GTK_SWITCH(w), autostart_get());
        g_signal_connect(w, "notify::active", G_CALLBACK(autostart_switched), NULL);
        gtk_box_append(GTK_BOX(card),
                       row_new("Start when you log in",
                               "Opens and mounts the vaults whose menu says so. The "
                               "window only appears if one needs a password.", w));
    }

    add_tray(section(page, "SYSTEM TRAY"));

    card = section(page, "WHAT MAY LEAVE THE APP");
    add_switch(card, "Mounting vaults as folders",
               "While mounted, every program you run can read the files.",
               &settings.allow_mount);
    add_switch(card, "Remove traces of mounted vaults",
               "Preview pictures and lists of recently used files that other programs "
               "make of them.", &settings.remove_traces);
    add_switch(card, "Opening files with other programs",
               "Such a program can use that file, but sees nothing else of the vault.",
               &settings.allow_open_with);
    add_switch(card, "Exporting files", NULL, &settings.allow_export);
    add_switch(card, "Saving keys in the keyring",
               "Whoever can unlock your desktop session can then open the vault.",
               &settings.allow_saved_keys);

    card = section(page, "OTHER");
    w = gtk_button_new();
    show_mount_dir(w);
    g_signal_connect(w, "clicked", G_CALLBACK(mount_dir_clicked), NULL);
    gtk_box_append(GTK_BOX(card), row_new("Folder for mounted vaults", NULL, w));
    add_switch(card, "Offer to wipe imported originals",
               "Asks after each import whether the unencrypted files should go.",
               &settings.ask_to_wipe);
    if (launcher_possible()) {
        w = gtk_switch_new();
        gtk_switch_set_active(GTK_SWITCH(w), launcher_get());
        g_signal_connect(w, "notify::active", G_CALLBACK(launcher_switched), NULL);
        gtk_box_append(GTK_BOX(card),
                       row_new("Entry in the applications menu",
                               "Then the desktop also knows the icon of this AppImage, and "
                               "that it opens vault files.", w));
    }
    w = gtk_button_new_with_label("Show");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(w), "app.keys");
    gtk_box_append(GTK_BOX(card), row_new("Keyboard shortcuts", NULL, w));

    w = label_new("PARTS THAT NEED OTHER PACKAGES", "section");
    gtk_widget_set_margin_top(w, 8);
    box_add(page, w, about(), NULL);
    w = wrapped_label("TuxFS " TUXFS_VERSION ", a port of DroidFS for Linux. Free "
                      "software under the GNU Affero General Public License 3.",
                      "caption");
    gtk_widget_set_margin_top(w, 12);
    gtk_box_append(GTK_BOX(page), w);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_box_append(GTK_BOX(box), scroll);
    gtk_window_set_child(win, box);

    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(
        GTK_SHORTCUT_CONTROLLER(keys),
        gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0),
                         gtk_callback_action_new(escape, NULL, NULL)));
    gtk_widget_add_controller(GTK_WIDGET(win), keys);
    g_signal_connect(win, "destroy", G_CALLBACK(closed), NULL);
    gtk_window_present(win);
}
