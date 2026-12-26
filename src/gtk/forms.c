/* TuxFS - forms: creating and adding vaults, passwords, recovery keys.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "ui.h"

/* ======================================================================== */
/* A window with fields, an error line and a button that takes a while       */
/* ======================================================================== */

typedef struct Entries Entries;
struct Entries {
    GtkWindow *win;
    GtkWidget *box, *error, *ok, *cancel, *spinner, *ok_label;
    void     (*submit)(Entries *f);
    TfVault   *tv;                  /* reference, may be NULL */
    bool       busy;                /* which also is a reference to win */
    GtkWidget *focus;               /* what had it before */
    /* Used by the forms below as they need them */
    GtkWidget *name, *place, *gocryptfs, *cryfs, *cipher, *plain_names;
    GtkWidget *packed, *repair;
    GtkWidget *old, *recovery, *pw1, *pw2, *meter, *meter_text, *save;
    char      *parent_dir;
};

static void form_free(gpointer p)
{
    Entries *f = p;
    g_clear_object(&f->tv);
    g_free(f->parent_dir);
    g_free(f);
}

static void form_error(Entries *f, const char *text)
{
    gtk_label_set_text(GTK_LABEL(f->error), text ? text : "");
    gtk_widget_set_visible(f->error, text != NULL);
}

static void form_busy(Entries *f, bool busy)
{
    /* An entry that has the focus must not become insensitive. */
    if (busy) {
        f->focus = gtk_window_get_focus(f->win);
        gtk_window_set_focus(f->win, NULL);
    }
    f->busy = busy;
    gtk_widget_set_visible(f->spinner, busy);
    gtk_spinner_set_spinning(GTK_SPINNER(f->spinner), busy);
    gtk_widget_set_sensitive(f->ok, !busy);
    gtk_widget_set_sensitive(f->cancel, !busy);
    for (GtkWidget *w = gtk_widget_get_first_child(f->box); w;
         w = gtk_widget_get_next_sibling(w))
        gtk_widget_set_sensitive(w, !busy);
    if (!busy && f->focus)
        gtk_window_set_focus(f->win, f->focus);
}

static void form_start(Entries *f)
{
    g_object_ref(f->win);
    form_busy(f, true);
}

/* Shows what went wrong, or closes the form. */
static void form_over(Entries *f, const GError *error)
{
    GtkWindow *win = f->win;
    form_busy(f, false);
    if (error)
        form_error(f, error->message);
    else
        gtk_window_destroy(win);
    g_object_unref(win);
}

static void form_ok(GtkWidget *w, gpointer data)
{
    Entries *f = data;
    if (!f->busy) {
        form_error(f, NULL);
        f->submit(f);
    }
}

static void form_cancel(GtkWidget *w, gpointer data)
{
    Entries *f = data;
    if (!f->busy)
        gtk_window_destroy(f->win);
}

static gboolean form_close(GtkWindow *w, gpointer data)
{
    return ((Entries *)data)->busy;    /* TRUE keeps it open */
}

static gboolean form_escape(GtkWidget *w, GVariant *args, gpointer data)
{
    form_cancel(w, data);
    return TRUE;
}

static Entries *form_new(const char *title, const char *body, const char *ok,
                      void (*submit)(Entries *f), TfVault *tv)
{
    Entries *f = g_new0(Entries, 1);
    GtkWidget *outer = vbox(14), *buttons = hbox(8), *bar = hbox(0);
    GtkWidget *inner = hbox(8), *scroll = gtk_scrolled_window_new(), *top = vbox(14);
    f->win = GTK_WINDOW(gtk_window_new());
    window_with_icon(GTK_WIDGET(f->win));
    f->submit = submit;
    f->tv = tv ? g_object_ref(tv) : NULL;
    g_object_set_data_full(G_OBJECT(f->win), "form", f, form_free);
    gtk_window_set_title(f->win, title);
    gtk_window_set_modal(f->win, TRUE);
    gtk_window_set_transient_for(f->win, main_window());
    gtk_window_set_default_size(f->win, 480, -1);
    gtk_window_set_resizable(f->win, FALSE);
    gtk_widget_set_visible(bar, FALSE);
    gtk_window_set_titlebar(f->win, bar);
    gtk_widget_add_css_class(GTK_WIDGET(f->win), "tuxfs");
    gtk_widget_add_css_class(GTK_WIDGET(f->win), "dialog");

    f->box = vbox(12);
    f->error = wrapped_label("", "error");
    f->spinner = gtk_spinner_new();
    f->ok_label = gtk_label_new(ok);
    box_add(inner, f->spinner, f->ok_label, NULL);
    f->ok = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(f->ok), inner);
    gtk_widget_add_css_class(f->ok, "suggested");
    f->cancel = text_button("Cancel", NULL);
    gtk_widget_set_visible(f->spinner, FALSE);
    gtk_widget_set_visible(f->error, FALSE);
    gtk_widget_add_css_class(buttons, "buttons");
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    box_add(buttons, f->cancel, f->ok, NULL);
    gtk_box_append(GTK_BOX(top), wrapped_label(title, "title-2"));
    if (body)
        gtk_box_append(GTK_BOX(top), wrapped_label(body, "dim"));
    gtk_box_append(GTK_BOX(top), f->box);
    /* On a small screen this part scrolls, while the buttons stay in sight. */
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), top);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),
                                                     TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll),
                                               dialog_max_height() - scaled(100));
    gtk_widget_add_css_class(outer, "dialog-content");
    gtk_widget_set_size_request(outer, scaled(440), -1);
    box_add(outer, scroll, f->error, buttons, NULL);
    GtkWidget *handle = gtk_window_handle_new();
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(handle), outer);
    gtk_window_set_child(f->win, handle);
    gtk_window_set_default_widget(f->win, f->ok);

    g_signal_connect(f->ok, "clicked", G_CALLBACK(form_ok), f);
    g_signal_connect(f->cancel, "clicked", G_CALLBACK(form_cancel), f);
    g_signal_connect(f->win, "close-request", G_CALLBACK(form_close), f);
    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(
        GTK_SHORTCUT_CONTROLLER(keys),
        gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Escape, 0),
                         gtk_callback_action_new(form_escape, f, NULL)));
    gtk_widget_add_controller(GTK_WIDGET(f->win), keys);
    return f;
}

static GtkWidget *field(Entries *f, const char *label, GtkWidget *w)
{
    GtkWidget *b = vbox(5), *l = label_new(label, "caption");
    gtk_accessible_update_relation(GTK_ACCESSIBLE(w),
                                   GTK_ACCESSIBLE_RELATION_LABELLED_BY, l, NULL,
                                   -1);
    box_add(b, l, w, NULL);
    gtk_box_append(GTK_BOX(f->box), b);
    return b;
}

static GtkWidget *password_entry(Entries *f)
{
    GtkWidget *e = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(e), TRUE);
    g_object_set(e, "activates-default", TRUE, NULL);
    return e;
}

static const char *text_of(GtkWidget *entry)
{
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

static void meter_update(GtkEditable *e, gpointer data)
{
    Entries *f = data;
    PasswordLevel level;
    double part;
    const char *text = password_judge(gtk_editable_get_text(e), &part, &level);
    gtk_widget_remove_css_class(f->meter, "weak");
    gtk_widget_remove_css_class(f->meter, "fair");
    if (level != PASSWORD_GOOD)
        gtk_widget_add_css_class(f->meter, level == PASSWORD_WEAK ? "weak" : "fair");
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(f->meter), part);
    gtk_label_set_text(GTK_LABEL(f->meter_text), text);
}

static void add_new_password(Entries *f, const char *label)
{
    GtkWidget *row = hbox(10);
    f->pw1 = password_entry(f);
    f->pw2 = password_entry(f);
    f->meter = gtk_progress_bar_new();
    f->meter_text = label_new("", "caption");
    gtk_widget_add_css_class(f->meter, "meter");
    gtk_widget_set_valign(f->meter, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(f->meter, TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(f->meter_text), PANGO_ELLIPSIZE_NONE);
    box_add(row, f->meter, f->meter_text, NULL);
    GtkWidget *b = field(f, label, f->pw1);
    gtk_box_append(GTK_BOX(b), row);
    field(f, "Repeat it", f->pw2);
    g_signal_connect(f->pw1, "changed", G_CALLBACK(meter_update), f);
    meter_update(GTK_EDITABLE(f->pw1), f);
}

static bool new_password_ok(Entries *f)
{
    if (!*text_of(f->pw1)) {
        form_error(f, "Please choose a password.");
        gtk_widget_grab_focus(f->pw1);
        return false;
    }
    if (!g_str_equal(text_of(f->pw1), text_of(f->pw2))) {
        form_error(f, "The passwords do not match.");
        gtk_widget_grab_focus(f->pw2);
        return false;
    }
    return true;
}

static void add_save_key(Entries *f)
{
    f->save = gtk_check_button_new_with_label("Save the key in the keyring");
    gtk_widget_set_tooltip_text(
        f->save, "Unlock without the password while you are logged in. What is "
                 "stored is a key derived from the password, not the password.");
    gtk_widget_set_visible(f->save, settings.allow_saved_keys);
    gtk_box_append(GTK_BOX(f->box), f->save);
}

/* ======================================================================== */
/* Recovery key                                                              */
/* ======================================================================== */

static void copy_key(GtkButton *b, gpointer data)
{
    clipboard_set_secret(g_object_get_data(G_OBJECT(b), "key"), copy_key, 60);
    gtk_button_set_label(b, "Copied for a minute");
}

static void show_key(TfVault *tv, const char *key, bool fresh)
{
    static const char *const labels[] = {"I have kept it safe", NULL};
    static const char *const close[] = {"Close", NULL};
    /* Two lines of four groups. Wrapping by itself would add a hyphen that is not
     * part of the key. */
    g_autofree char *lines = g_strdup(key);
    if (strlen(lines) == 71) {
        g_free(lines);
        lines = g_strdup_printf("%.36s\n%s", key, key + 36);
    }
    GtkWidget *box = vbox(10), *text = wrapped_label(lines, "keybox");
    GtkWidget *copy = text_button("Copy", NULL);
    gtk_label_set_selectable(GTK_LABEL(text), TRUE);
    gtk_label_set_wrap(GTK_LABEL(text), FALSE);
    g_object_set_data_full(G_OBJECT(copy), "key", g_strdup(key), g_free);
    g_signal_connect(copy, "clicked", G_CALLBACK(copy_key), NULL);
    gtk_widget_set_halign(copy, GTK_ALIGN_START);
    box_add(box, text, copy, NULL);
    g_autofree char *title = g_strdup_printf("Recovery key of “%s”", tv->name);
    dialog_show(NULL, title,
                "This opens the vault if the password is forgotten, or if "
                "gocryptfs.conf is lost. Write it down and keep it away from "
                "this computer: whoever has it can read everything.",
                box, fresh ? labels : close, DIALOG_NORMAL, NULL, NULL);
}

static void recovery_done(TfVault *tv, const char *key, GError *error, gpointer data)
{
    if (!error)
        show_key(tv, key, false);
    form_over(data, error);
}

static void recovery_submit(Entries *f)
{
    form_start(f);
    vault_ask_recovery_key(f->tv, text_of(f->old), recovery_done, f);
}

static void recovery_key_show(TfVault *tv)
{
    Entries *f = form_new("Show the recovery key",
                       "Enter the password to see the key that opens this vault "
                       "without it.", "Show", recovery_submit, tv);
    f->old = password_entry(f);
    field(f, "Password", f->old);
    gtk_window_present(f->win);
    gtk_widget_grab_focus(f->old);
}

/* ======================================================================== */
/* Changing and resetting the password                                       */
/* ======================================================================== */

static void password_done(TfVault *tv, const char *result, GError *error, gpointer data)
{
    form_over(data, error);
}

static void change_submit(Entries *f)
{
    if (!new_password_ok(f))
        return;
    form_start(f);
    vault_set_password(f->tv, text_of(f->old), text_of(f->pw1), password_done, f);
}

static void change_password_show(TfVault *tv)
{
    Entries *f = form_new("Change the password",
                       "The files stay as they are; only the key to them is "
                       "locked anew. Copies of the vault made earlier still open "
                       "with the old password.", "Change", change_submit, tv);
    f->old = password_entry(f);
    field(f, "Current password", f->old);
    add_new_password(f, "New password");
    gtk_window_present(f->win);
    gtk_widget_grab_focus(f->old);
}

static void reset_submit(Entries *f)
{
    if (!*text_of(f->recovery)) {
        form_error(f, "Please enter the recovery key.");
        return;
    }
    if (!new_password_ok(f))
        return;
    form_start(f);
    vault_reset_with_key(f->tv, text_of(f->recovery), text_of(f->pw1), password_done, f);
}

static void recovery_reset_show(TfVault *tv)
{
    Entries *f = form_new("Set a new password",
                       "This takes the recovery key you were shown when the vault "
                       "was created. Without the key or the password, nobody can "
                       "open it, TuxFS included.", "Set password", reset_submit, tv);
    f->recovery = gtk_entry_new();
    gtk_widget_add_css_class(f->recovery, "mono");
    gtk_entry_set_placeholder_text(GTK_ENTRY(f->recovery), "xxxxxxxx-xxxxxxxx-…");
    field(f, "Recovery key", f->recovery);
    add_new_password(f, "New password");
    gtk_window_present(f->win);
    gtk_widget_grab_focus(f->recovery);
}

/* ======================================================================== */
/* Creating a vault                                                          */
/* ======================================================================== */

static void create_done(TfVault *tv, const char *recovery, GError *error, gpointer data)
{
    Entries *f = data;
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME))
        f->focus = f->name;
    if (recovery)
        show_key(tv, recovery, true);
    form_over(f, error);
}

static bool is_packed(Entries *f)
{
    return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(f->packed));
}

static bool is_cryfs(Entries *f)
{
    return gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(f->cryfs));
}

static void create_submit(Entries *f)
{
    if (!*text_of(f->name)) {
        form_error(f, "Please give the vault a name.");
        gtk_widget_grab_focus(f->name);
        return;
    }
    if (!new_password_ok(f))
        return;
    NewVault n = {
        .name = text_of(f->name),
        .folder = f->parent_dir,
        .packed = is_packed(f),
        .password = text_of(f->pw1),
        .type = is_cryfs(f) ? VAULT_CRYFS : VAULT_GOCRYPTFS,
        .plaintext_names = gtk_check_button_get_active(GTK_CHECK_BUTTON(f->plain_names)),
        .save_key = gtk_check_button_get_active(GTK_CHECK_BUTTON(f->save)),
        .repair = gtk_check_button_get_active(GTK_CHECK_BUTTON(f->repair)) ? 10 : 0};
    n.cipher = vault_ciphers(n.type)[gtk_drop_down_get_selected(GTK_DROP_DOWN(f->cipher))];
    form_start(f);
    vault_make(&n, create_done, f);
}

static void place_update(GtkWidget *w, gpointer data)
{
    Entries *f = data;
    g_autofree char *path = vault_place(f->parent_dir, text_of(f->name), is_packed(f));
    g_autofree char *shown = home_relative(path ? path : f->parent_dir);
    gtk_label_set_text(GTK_LABEL(f->place), shown);
}

static void type_changed(GtkWidget *w, gpointer data)
{
    Entries *f = data;
    VaultType t = is_cryfs(f) ? VAULT_CRYFS : VAULT_GOCRYPTFS;
    g_autoptr(GtkStringList) names = gtk_string_list_new(NULL);
    for (const char *const *c = vault_ciphers(t); *c; c++) {
        g_autofree char *up = t == VAULT_CRYFS ? g_ascii_strup(*c, -1) : NULL;
        gtk_string_list_append(names, up ? up : *c);
    }
    gtk_drop_down_set_model(GTK_DROP_DOWN(f->cipher), G_LIST_MODEL(names));
    gtk_widget_set_visible(f->plain_names, t == VAULT_GOCRYPTFS);
}

static void place_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GtkWindow) win = data;
    g_autoptr(GFile) dir =
        gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(src), res, NULL);
    Entries *f = g_object_get_data(G_OBJECT(win), "form");
    char *path = dir ? g_file_get_path(dir) : NULL;
    if (path && f) {
        g_free(f->parent_dir);
        f->parent_dir = path;
        place_update(NULL, f);
    }
}

static void choose_place(GtkButton *b, gpointer data)
{
    Entries *f = data;
    g_autoptr(GtkFileDialog) d = gtk_file_dialog_new();
    g_autoptr(GFile) start = g_file_new_for_path(f->parent_dir);
    gtk_file_dialog_set_title(d, "Where should the vault go?");
    gtk_file_dialog_set_initial_folder(d, start);
    gtk_file_dialog_select_folder(d, f->win, NULL, place_chosen,
                                  g_object_ref(f->win));
}

static GtkWidget *type_choice(const char *name, const char *text)
{
    GtkWidget *b = gtk_toggle_button_new(), *box = vbox(4);
    gtk_accessible_update_property(GTK_ACCESSIBLE(b), GTK_ACCESSIBLE_PROPERTY_LABEL, name,
                                   GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, text, -1);
    GtkWidget *l = wrapped_label(text, "caption");
    gtk_label_set_max_width_chars(GTK_LABEL(l), 24);
    gtk_label_set_yalign(GTK_LABEL(l), 0);
    gtk_widget_set_vexpand(l, TRUE);
    box_add(box, label_new(name, "heading"), l, NULL);
    gtk_button_set_child(GTK_BUTTON(b), box);
    gtk_widget_add_css_class(b, "choice");
    gtk_widget_set_hexpand(b, TRUE);
    return b;
}

static void create_vault_show(void)
{
    Entries *f = form_new("Create a vault", NULL, "Create", create_submit, NULL);
    GtkWidget *types = hbox(10), *place = hbox(8), *advanced = vbox(10);
    f->parent_dir = g_strdup(g_get_home_dir());
    f->name = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(f->name), "For example: Personal");
    gtk_entry_set_activates_default(GTK_ENTRY(f->name), TRUE);
    f->place = label_new("", "caption");
    gtk_label_set_ellipsize(GTK_LABEL(f->place), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(f->place, TRUE);
    GtkWidget *change = text_button("Change place…", "link");
    box_add(place, icon_new(ICON("folder"), 16), f->place, change, NULL);
    GtkWidget *b = field(f, "Name", f->name);
    gtk_box_append(GTK_BOX(b), place);

    GtkWidget *kind = hbox(0), *keep = hbox(8), *keep_label = label_new("Keep it in", NULL);
    GtkWidget *folder = gtk_toggle_button_new_with_label("A folder");
    f->packed = gtk_toggle_button_new_with_label("One file");
    gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(f->packed), GTK_TOGGLE_BUTTON(folder));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(folder), TRUE);
    gtk_widget_set_tooltip_text(folder, "The usual way. Every program for these formats "
                                        "can use it.");
    gtk_widget_set_tooltip_text(f->packed, "Easy to move or to send. Takes longer to open "
                                           "and to lock.");
    gtk_widget_add_css_class(kind, "segmented");
    gtk_widget_set_hexpand(keep_label, TRUE);
    box_add(kind, folder, f->packed, NULL);
    box_add(keep, keep_label, kind, NULL);
    gtk_box_append(GTK_BOX(f->box), keep);
    g_signal_connect(f->packed, "toggled", G_CALLBACK(place_update), f);

    f->gocryptfs = type_choice("gocryptfs",
                               "Fast. Hides names and contents, but not file "
                               "sizes and how folders are nested.");
    f->cryfs = type_choice("CryFS",
                           "Slower. Also hides sizes and folder structure, and "
                           "notices when old files are put back.");
    gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(f->cryfs),
                                GTK_TOGGLE_BUTTON(f->gocryptfs));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(f->gocryptfs), TRUE);
    gtk_box_set_homogeneous(GTK_BOX(types), TRUE);
    box_add(types, f->gocryptfs, f->cryfs, NULL);
    field(f, "Format", types);

    add_new_password(f, "Password");
    add_save_key(f);

    f->cipher = gtk_drop_down_new(NULL, NULL);
    f->plain_names = gtk_check_button_new_with_label("Leave file names readable");
    GtkWidget *cipher = hbox(12), *cl = label_new("Cipher", NULL);
    gtk_widget_set_hexpand(cl, TRUE);
    box_add(cipher, cl, f->cipher, NULL);
    f->repair = gtk_check_button_new_with_label("Keep repair data (about 10 % more space)");
    gtk_widget_set_tooltip_text(f->repair, "Brings damaged files back, for example when a "
                                           "disk begins to fail.");
    box_add(advanced, cipher, f->plain_names, f->repair, NULL);
    gtk_widget_set_margin_top(advanced, 8);
    GtkWidget *more = gtk_expander_new("More options");
    gtk_expander_set_child(GTK_EXPANDER(more), advanced);
    gtk_box_append(GTK_BOX(f->box), more);

    g_signal_connect(f->name, "changed", G_CALLBACK(place_update), f);
    g_signal_connect(change, "clicked", G_CALLBACK(choose_place), f);
    g_signal_connect(f->cryfs, "toggled", G_CALLBACK(type_changed), f);
    type_changed(NULL, f);
    place_update(NULL, f);
    gtk_window_present(f->win);
    gtk_widget_grab_focus(f->name);
}

/* ======================================================================== */
/* Adding an existing one                                                    */
/* ======================================================================== */

static void existing_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GFile) dir =
        gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(src), res, NULL);
    g_autofree char *path = dir ? g_file_get_path(dir) : NULL;
    if (path) {
        file_dialog_led_to(dir, true);
        vaults_add_path(path);
    }
}

void add_existing_show(void)
{
    g_autoptr(GtkFileDialog) d =
        file_dialog_new("Choose the folder of an existing vault", NULL);
    gtk_file_dialog_select_folder(d, main_window(), NULL, existing_chosen, NULL);
}

static void file_chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GFile) f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, NULL);
    g_autofree char *path = f ? g_file_get_path(f) : NULL;
    if (path) {
        file_dialog_led_to(f, true);
        vaults_add_path(path);
    }
}

void add_file_show(void)
{
    g_autoptr(GtkFileDialog) d = file_dialog_new("Choose a vault file", NULL);
    g_autoptr(GListStore) filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_autoptr(GtkFileFilter) ours = gtk_file_filter_new(), any = gtk_file_filter_new();
    gtk_file_filter_set_name(ours, "Vault files");
    gtk_file_filter_add_pattern(ours, "*" PACK_SUFFIX);
    gtk_file_filter_set_name(any, "All files");
    gtk_file_filter_add_pattern(any, "*");
    g_list_store_append(filters, ours);
    g_list_store_append(filters, any);
    gtk_file_dialog_set_filters(d, G_LIST_MODEL(filters));
    gtk_file_dialog_open(d, main_window(), NULL, file_chosen, NULL);
}

/* ======================================================================== */
/* Another name, and how much repair data to keep                            */
/* ======================================================================== */

static void renamed(const char *text, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (text && *text)
        vault_rename_to(tv, text);
}

typedef struct {
    TfVault   *tv;
    GtkWidget *amount;
    int        check, ok;           /* numbers of the buttons */
} Amount;

static void amount_chosen(int response, GtkWidget *extra, gpointer data)
{
    Amount *a = data;
    guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(a->amount));
    if (response == a->ok)
        repair_choose(a->tv, repair_amounts[i]);
    else if (response == a->check)
        repair_check(a->tv);
    g_object_unref(a->tv);
    g_free(a);
}

static void repair_data_show(TfVault *tv)
{
    bool have;
    g_autofree char *about = repair_about(tv, &have);
    g_autofree char *title = g_strdup_printf("Repair data for “%s”", tv->name);
    const char *labels[] = {"Cancel", have ? "Check and repair…" : "OK", have ? "OK" : NULL,
                            NULL};
    GtkWidget *box = vbox(12), *card = card_new();
    g_autoptr(GtkStringList) names = gtk_string_list_new(NULL);
    Amount *a = g_new(Amount, 1);
    *a = (Amount){g_object_ref(tv), NULL, have ? 1 : -2, have ? 2 : 1};
    for (guint i = 0; repair_amounts[i] >= 0; i++)
        gtk_string_list_take(names, i ? g_strdup_printf("%d %% of the size", repair_amounts[i])
                                      : g_strdup("None"));
    a->amount = gtk_drop_down_new(G_LIST_MODEL(g_steal_pointer(&names)), NULL);
    for (guint i = 0; repair_amounts[i] >= 0; i++)
        if (tv->repair >= repair_amounts[i])
            gtk_drop_down_set_selected(GTK_DROP_DOWN(a->amount), i);
    gtk_box_append(GTK_BOX(card), row_new("Extra space", NULL, a->amount));
    box_add(box, card, wrapped_label(about, "caption"), NULL);
    dialog_show(NULL, title,
                "If a part of the vault gets damaged, by a failing disk for example, "
                "this brings it back. It is made from the encrypted files, for any "
                "kind of vault. It does not replace a backup.",
                box, labels, DIALOG_NORMAL, amount_chosen, a);
}

void front_form(Form form, TfVault *tv)
{
    switch (form) {
    case FORM_CREATE:
        create_vault_show();
        break;
    case FORM_RENAME:
        prompt_show(NULL, "Name of this vault", tv->name, -1, "Rename", renamed,
                    g_object_ref(tv));
        break;
    case FORM_PASSWORD:
        change_password_show(tv);
        break;
    case FORM_RECOVERY:
        recovery_key_show(tv);
        break;
    case FORM_RESET:
        recovery_reset_show(tv);
        break;
    case FORM_REPAIR_DATA:
        repair_data_show(tv);
        break;
    }
}
