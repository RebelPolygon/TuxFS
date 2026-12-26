/* TuxFS - what the shared part wants from the GTK front end, as far as it is not in the
 * files for the window, the forms and the pictures.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

/* ---- the program ------------------------------------------------------------------- */

void front_end(void)
{
    main_window_remember();
    g_application_quit(g_application_get_default());
}

void front_hold_session(const char *why, bool work)
{
    GtkApplication *app = GTK_APPLICATION(g_application_get_default());
    static guint cookie;
    guint before = cookie;
    cookie = why ? gtk_application_inhibit(app, main_window(), GTK_APPLICATION_INHIBIT_LOGOUT |
                                               (work ? GTK_APPLICATION_INHIBIT_SUSPEND : 0), why)
                 : 0;
    if (before)
        gtk_application_uninhibit(app, before);
}

/* Dialogs hold up the window until they are answered, others do not. */
bool front_has_dialogs(void)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) w = g_list_model_get_item(windows, i);
        if (gtk_window_get_modal(w) && gtk_widget_get_visible(GTK_WIDGET(w)))
            return true;
    }
    return false;
}

void front_hide(void)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = g_list_model_get_n_items(windows); i-- > 0;) {
        g_autoptr(GtkWindow) w = g_list_model_get_item(windows, i);
        if (w != main_window() && !gtk_window_get_modal(w))
            gtk_window_destroy(w);
    }
    main_window_hide();
}

bool front_has_focus(void)
{
    GListModel *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); i++) {
        g_autoptr(GtkWindow) w = g_list_model_get_item(windows, i);
        if (gtk_window_is_active(w))
            return true;
    }
    return false;
}

void front_settings_changed(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        Explorer *ex = main_window_explorer(tv);
        if (ex)
            explorer_settings_changed(ex);
    }
    prefs_refresh();
}

/* ---- files and folders of this computer ------------------------------------------------ */

typedef struct {
    ChosenFunc func;
    gpointer   data;
    bool       folder;
} Choice;

static void chosen(GObject *src, GAsyncResult *res, gpointer data)
{
    Choice *c = data;
    GtkFileDialog *d = GTK_FILE_DIALOG(src);
    g_autoptr(GFile) f = c->folder ? gtk_file_dialog_select_folder_finish(d, res, NULL)
                                   : gtk_file_dialog_save_finish(d, res, NULL);
    g_autofree char *path = f ? g_file_get_path(f) : NULL;
    if (f)
        file_dialog_led_to(f, !c->folder);
    if (f && !path)
        toast("That place is not a folder of this computer");
    c->func(path, c->data);
    g_free(c);
}

static Choice *choice_new(ChosenFunc func, gpointer data, bool folder)
{
    Choice *c = g_new(Choice, 1);
    *c = (Choice){func, data, folder};
    return c;
}

void front_choose_folder(const char *title, const char *button, ChosenFunc func,
                         gpointer data)
{
    g_autoptr(GtkFileDialog) d = file_dialog_new(title, button);
    gtk_file_dialog_select_folder(d, main_window(), NULL, chosen,
                                  choice_new(func, data, true));
}

void front_choose_new_file(const char *title, const char *name, ChosenFunc func,
                           gpointer data)
{
    g_autoptr(GtkFileDialog) d = file_dialog_new(title, NULL);
    gtk_file_dialog_set_initial_name(d, name);
    gtk_file_dialog_save(d, main_window(), NULL, chosen, choice_new(func, data, false));
}

static void launched(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GError) e = NULL;
    if (!gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(src), res, &e) &&
        !g_error_matches(e, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED))
        toast("No program could be started: %s", e->message);
}

void front_launch(const char *path, LaunchHow how, bool writable)
{
    g_autoptr(GFile) file = g_file_new_for_path(path);
    g_autoptr(GtkFileLauncher) l = gtk_file_launcher_new(file);
    if (how == LAUNCH_SHOW) {
        gtk_file_launcher_open_containing_folder(l, main_window(), NULL, NULL, NULL);
        return;
    }
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_file_launcher_set_always_ask(l, how == LAUNCH_CHOOSE);
#endif
#if GTK_CHECK_VERSION(4, 14, 0)
    gtk_file_launcher_set_writable(l, writable);
#endif
    gtk_file_launcher_launch(l, main_window(), NULL, launched, NULL);
}

/* ---- vaults ------------------------------------------------------------------------------- */

void front_vault_locked(const Vault *vault)
{
    clipboard_forget(vault);
    dialogs_dismiss(vault);
}

static Viewer *unsaved_text(TfVault *tv)
{
    Explorer *ex = main_window_explorer(tv);
    Viewer *v = ex ? explorer_viewer(ex) : NULL;
    return v && v->unsaved ? v : NULL;
}

bool front_unsaved(TfVault *tv)
{
    return unsaved_text(tv) != NULL;
}

char *front_unsaved_name(TfVault *tv)
{
    Viewer *v = unsaved_text(tv);
    g_autofree char *name = display_name(v ? vault_path_name(v->path) : "");
    return g_strdup_printf("“%s”", name);
}

void front_save(TfVault *tv, SavedFunc func, gpointer data)
{
    Viewer *v = unsaved_text(tv);
    if (v && v->save)
        v->save(v, func, data);
    else
        func(true, data);
}

bool front_rescue(TfVault *tv, char **kept)
{
    Viewer *v = unsaved_text(tv);
    g_autofree char *name = v && v->rescue ? v->rescue(v) : NULL;
    *kept = name ? g_strdup_printf("“%s”", name) : NULL;
    return !v || name;
}
