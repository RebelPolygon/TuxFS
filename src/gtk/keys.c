/* TuxFS - the overview of keyboard shortcuts.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

static GtkWindow *win;

/* Keys are written as accelerators, several of them with blanks between. */
static const struct {
    const char *section, *what, *keys;
} list[] = {
    {"ANYWHERE", "Create a vault", "<Control>n"},
    {NULL, "Add an existing vault", "<Control>o"},
    {NULL, "Lock the vault", "<Control>l"},
    {NULL, "Lock all vaults", "<Control><Shift>l"},
    {NULL, "Show or hide the list of vaults", "F9"},
    {NULL, "Full screen", "F11"},
    {NULL, "Settings", "<Control>comma"},
    {NULL, "This overview", "F1 <Control>question"},
    {NULL, "Quit", "<Control>q"},

    {"FILES", "Search, or simply start typing", "<Control>f"},
    {NULL, "Import files", "<Control>i"},
    {NULL, "Export the selected files", "<Control>e"},
    {NULL, "Cut, copy, paste", "<Control>x <Control>c <Control>v"},
    {NULL, "Select everything", "<Control>a"},
    {NULL, "New folder", "<Control><Shift>n"},
    {NULL, "Rename", "F2"},
    {NULL, "Delete", "Delete"},
    {NULL, "To the folder above", "BackSpace <Alt>Up"},
    {NULL, "Back, forward", "<Alt>Left <Alt>Right"},
    {NULL, "Look for changes", "F5"},
    {NULL, "Menu for the selected files", "Menu <Shift>F10"},

    {"VIEWERS", "Back to the files", "Escape"},
    {NULL, "Full screen, except for texts", "f"},

    {"FILMS AND MUSIC", "Pause", "space k"},
    {NULL, "Jump back, ahead", "Left Right"},
    {NULL, "Louder, quieter, silent", "Up Down m"},
    {NULL, "Previous, next", "p n"},
    {NULL, "Repeat one, all or none", "r"},

    {"PICTURES", "Previous, next", "Left Right"},
    {NULL, "Closer, farther", "plus minus"},
    {NULL, "Whole picture, real size", "0 1"},
    {NULL, "Turn left, right", "l r"},
    {NULL, "Save it turned like this", "<Control>s"},
    {NULL, "Slide show", "space"},
    {NULL, "Delete", "Delete"},

    {"PDF FILES", "Previous, next page", "Left Right"},
    {NULL, "First, last page", "Home End"},
    {NULL, "Scroll by a screen", "Page_Up Page_Down"},
    {NULL, "Closer, farther, whole width", "plus minus 0"},
    {NULL, "Find", "<Control>f"},
    {NULL, "Next, previous match", "F3 <Shift>F3"},
    {NULL, "Copy the selected text", "<Control>c"},

    {"TEXTS", "Save", "<Control>s"},
    {NULL, "Find", "<Control>f"},
    {NULL, "Next, previous match", "F3 <Shift>F3"},
};

static GtkWidget *caps(const char *keys)
{
    GtkWidget *b = hbox(6);
    g_auto(GStrv) each = g_strsplit(keys, " ", -1);
    for (int i = 0; each[i]; i++) {
        guint key;
        GdkModifierType mods;
        g_autofree char *text = NULL;
        if (gtk_accelerator_parse(each[i], &key, &mods))
            text = gtk_accelerator_get_label(key, mods);
        gtk_box_append(GTK_BOX(b), label_new(text ? text : each[i], "key"));
    }
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    return b;
}

static gboolean escape(GtkWidget *w, GVariant *args, gpointer data)
{
    gtk_window_close(win);
    return TRUE;
}

static void closed(GtkWidget *w, gpointer data)
{
    win = NULL;
}

void keys_show(void)
{
    if (win) {
        gtk_window_present(win);
        return;
    }
    win = GTK_WINDOW(gtk_window_new());
    window_with_icon(GTK_WIDGET(win));
    GtkWidget *page = vbox(8), *scroll = gtk_scrolled_window_new(), *card = NULL;
    GtkWidget *header = header_new(HEADER_ALONE);
    gtk_widget_add_css_class(GTK_WIDGET(win), "tuxfs");
    gtk_window_set_title(win, "Keyboard shortcuts");
    gtk_window_set_transient_for(win, main_window());
    gtk_window_set_default_size(win, 520, 640);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(header),
                                    label_new("Keyboard shortcuts", "heading"));
    gtk_window_set_titlebar(win, header);
    gtk_widget_set_margin_start(page, 20);
    gtk_widget_set_margin_end(page, 20);
    gtk_widget_set_margin_bottom(page, 24);
    for (guint i = 0; i < G_N_ELEMENTS(list); i++) {
        if (list[i].section) {
            GtkWidget *title = label_new(list[i].section, "section");
            gtk_widget_set_margin_top(title, 8);
            card = card_new();
            gtk_widget_add_css_class(card, "tight");
            box_add(page, title, card, NULL);
        }
        gtk_box_append(GTK_BOX(card), row_new(list[i].what, NULL, caps(list[i].keys)));
    }
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_window_set_child(win, scroll);

    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(
        GTK_SHORTCUT_CONTROLLER(keys),
        gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0),
                         gtk_callback_action_new(escape, NULL, NULL)));
    gtk_widget_add_controller(GTK_WIDGET(win), keys);
    g_signal_connect(win, "destroy", G_CALLBACK(closed), NULL);
    gtk_window_present(win);
}
