/* TuxFS - reading and writing text.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

typedef struct {
    Viewer         base;
    TextFile      *file;
    GtkWidget     *title, *save, *info, *spinner;
    FindBar       *findbar;
    GtkTextView   *view;
    GtkTextBuffer *text;
    bool           loaded, saving;
    guint          serial, saved_serial;    /* serial goes up with every change */
    SavedFunc      then;            /* waits for all to be saved, or NULL */
    gpointer       then_data;
    char          *rescued;         /* the name it got when it was at this serial */
    guint          rescued_serial;
} TextViewer;

static char *whole_text(TextViewer *v)
{
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(v->text, &a, &b);
    return gtk_text_buffer_get_text(v->text, &a, &b, TRUE);
}

/* ---- loading and saving -------------------------------------------------------------- */

static void update_state(TextViewer *v)
{
    GtkTextIter i;
    g_autofree char *name = display_name(vault_path_name(v->base.path));
    g_autofree char *title = g_strconcat(v->base.unsaved ? "• " : "", name, NULL);
    gtk_label_set_text(GTK_LABEL(v->title), title);
    gtk_widget_set_visible(v->save, !v->file->read_only);
    gtk_widget_set_sensitive(v->save, v->base.unsaved && !v->saving);
    if (!v->loaded)
        return;
    gtk_text_buffer_get_iter_at_mark(v->text, &i, gtk_text_buffer_get_insert(v->text));
    g_autofree char *info = g_strdup_printf(
        "%s%s%s · line %d, column %d",
        v->file->cut_up      ? "read-only, as very long lines are broken up · "
        : v->file->read_only ? "read-only · " : "",
        v->file->encoding, v->file->crlf ? ", Windows line ends" : "",
        gtk_text_iter_get_line(&i) + 1, gtk_text_iter_get_line_offset(&i) + 1);
    gtk_label_set_text(GTK_LABEL(v->info), info);
}

static void modified_changed(GtkTextBuffer *b, gpointer data)
{
    TextViewer *v = data;
    v->base.unsaved = v->loaded && gtk_text_buffer_get_modified(b);
    something_to_lose();
    update_state(v);
}

static void changed(GtkTextBuffer *b, gpointer data)
{
    ((TextViewer *)data)->serial++;
}

static void cursor_moved(GtkTextBuffer *b, GParamSpec *p, gpointer data)
{
    update_state(data);
}

static void left_after_error(int response, GtkWidget *extra, gpointer data)
{
    viewer_leave(data);
    viewer_unref(data);
}

static void show_loaded(const char *text, const char *problem, gpointer data)
{
    static const char *const ok[] = {"OK", NULL};
    TextViewer *v = data;
    GtkTextIter start;
    gtk_widget_set_visible(v->spinner, FALSE);
    if (problem) {
        dialog_show(v->base.page, "The file cannot be shown", problem, NULL, ok,
                    DIALOG_NORMAL, left_after_error, viewer_ref(&v->base));
        return;
    }
    gtk_text_buffer_begin_irreversible_action(v->text);
    gtk_text_buffer_set_text(v->text, text, -1);
    gtk_text_buffer_end_irreversible_action(v->text);
    gtk_text_buffer_set_modified(v->text, FALSE);
    gtk_text_buffer_get_start_iter(v->text, &start);
    gtk_text_buffer_place_cursor(v->text, &start);
    gtk_text_view_set_editable(v->view, !v->file->read_only);
    v->loaded = true;
    update_state(v);
    gtk_widget_grab_focus(GTK_WIDGET(v->view));
}

static void save(TextViewer *v, bool force);

/* Tells whoever waits for it. */
static void save_ended(TextViewer *v, bool ok)
{
    SavedFunc then = g_steal_pointer(&v->then);
    if (then)
        then(ok, v->then_data);
}

static void overwrite_answered(int response, GtkWidget *extra, gpointer data)
{
    TextViewer *v = data;
    if (response == 1 && !v->base.gone)
        save(v, true);
    else
        save_ended(v, false);
    viewer_unref(&v->base);
}

static void saved(bool by_others, const char *problem, gpointer data)
{
    static const char *const labels[] = {"Cancel", "Overwrite", NULL};
    TextViewer *v = data;
    v->saving = false;
    if (by_others) {
        dialog_show(v->base.page, "The file was changed by somebody else",
                    "Another program wrote to it after it was opened here. Saving "
                    "replaces that with your text.", NULL, labels,
                    DIALOG_DESTRUCTIVE, overwrite_answered,
                    viewer_ref(&v->base));
    } else if (problem) {
        g_autofree char *body = g_strdup_printf(
            "%s. The text is still here; try again, or copy it elsewhere.", problem);
        tell("The file was not saved", body);
        save_ended(v, false);
    } else if (v->saved_serial == v->serial) {
        gtk_text_buffer_set_modified(v->text, FALSE);
        toast("Saved");
        save_ended(v, true);
    } else if (v->then) {
        save(v, false);             /* what was typed in the meantime, too */
    }
    if (!v->base.gone)
        update_state(v);
}

static void save(TextViewer *v, bool force)
{
    if (v->base.gone || v->saving || v->file->read_only || !v->loaded)
        return;
    g_autofree char *text = whole_text(v);
    v->saving = true;
    v->saved_serial = v->serial;
    text_file_save(v->file, text, force, saved, v);
    update_state(v);
}

/* ---- leaving ---------------------------------------------------------------------------- */

static void text_save(Viewer *base, SavedFunc func, gpointer data)
{
    TextViewer *v = (TextViewer *)base;
    save_ended(v, false);           /* somebody else has the say now */
    v->then = func;
    v->then_data = data;
    if (!v->saving)
        save(v, false);
}

static void leave_saved(bool ok, gpointer data)
{
    Viewer *base = data;
    if (ok && !base->gone)
        viewer_leave(base);
    viewer_unref(base);
}

static void leave_answered(int response, GtkWidget *extra, gpointer data)
{
    Viewer *base = data;
    if (response == 1 && !base->gone) {
        base->unsaved = false;
        viewer_leave(base);
    } else if (response == 2 && !base->gone) {
        text_save(base, leave_saved, viewer_ref(base));
    }
    viewer_unref(base);
}

static void text_close(Viewer *base)
{
    static const char *const labels[] = {"Cancel", "Discard", "Save", NULL};
    if (!base->unsaved) {
        viewer_leave(base);
        return;
    }
    g_autofree char *name = display_name(vault_path_name(base->path));
    g_autofree char *title = g_strdup_printf("Save the changes to “%s”?", name);
    dialog_show(base->page, title, "Without saving, what you changed is lost.", NULL,
                labels, DIALOG_NORMAL, leave_answered, viewer_ref(base));
}

/* It still counts as not saved, in case the vault stays open after all. */
static char *text_rescue(Viewer *base)
{
    TextViewer *v = (TextViewer *)base;
    if (!v->rescued || v->rescued_serial != v->serial) {
        g_autofree char *text = whole_text(v);
        g_free(v->rescued);
        v->rescued = text_file_rescue(v->file, text);
        v->rescued_serial = v->serial;
    }
    return g_strdup(v->rescued);
}

/* ---- finding ------------------------------------------------------------------------------- */

static void find(const char *what, int step, gpointer data)
{
    TextViewer *v = data;
    GtkTextIter a, b, from, start, end;
    const bool back = step < 0;
    if (!what) {
        find_bar_close(v->findbar, GTK_WIDGET(v->view));
        return;
    }
    if (!*what) {
        find_bar_say(v->findbar, "");
        return;
    }
    gtk_text_buffer_get_bounds(v->text, &start, &end);
    gtk_text_buffer_get_selection_bounds(v->text, &a, &b);
    from = step > 0 ? b : a;
    const GtkTextSearchFlags how =
        GTK_TEXT_SEARCH_CASE_INSENSITIVE | GTK_TEXT_SEARCH_TEXT_ONLY;
    bool ok = back ? gtk_text_iter_backward_search(&from, what, how, &a, &b, NULL)
                   : gtk_text_iter_forward_search(&from, what, how, &a, &b, NULL);
    if (!ok)                        /* go around */
        ok = back ? gtk_text_iter_backward_search(&end, what, how, &a, &b, NULL)
                  : gtk_text_iter_forward_search(&start, what, how, &a, &b, NULL);
    find_bar_say(v->findbar, ok ? "" : "Not found");
    if (ok) {
        gtk_text_buffer_select_range(v->text, &a, &b);
        gtk_text_view_scroll_to_iter(v->view, &a, 0.15, FALSE, 0, 0);
    }
}

static void find_clicked(GtkWidget *b, gpointer data)
{
    TextViewer *v = data;
    if (find_bar_is_open(v->findbar))
        find_bar_close(v->findbar, GTK_WIDGET(v->view));
    else
        find_bar_open(v->findbar);
}

/* ---- the page ------------------------------------------------------------------------- */

static bool text_key(Viewer *base, guint key, GdkModifierType state)
{
    TextViewer *v = (TextViewer *)base;
    if (state == GDK_CONTROL_MASK && key == GDK_KEY_s) {
        if (base->unsaved)
            save(v, false);
    } else if (state == GDK_CONTROL_MASK && key == GDK_KEY_f) {
        find_bar_open(v->findbar);
    } else if (key == GDK_KEY_F3 && !(state & ~(guint)GDK_SHIFT_MASK)) {
        find_bar_step(v->findbar, state == GDK_SHIFT_MASK ? -1 : 1);
    } else if (key == GDK_KEY_Escape && !state && find_bar_is_open(v->findbar)) {
        find_bar_close(v->findbar, GTK_WIDGET(v->view));
    } else {
        return false;
    }
    return true;
}

static void leave_clicked(GtkWidget *b, gpointer data)
{
    text_close(data);
}

static void save_clicked(GtkWidget *b, gpointer data)
{
    save(data, false);
}

static void copy_selection(GtkTextView *view, gpointer data)
{
    TextViewer *v = data;
    GtkTextIter a, b;
    if (gtk_text_buffer_get_selection_bounds(v->text, &a, &b)) {
        g_autofree char *text = gtk_text_buffer_get_text(v->text, &a, &b, FALSE);
        clipboard_set_secret(text, v->base.vault, 0);
    }
    g_signal_stop_emission_by_name(view, "copy-clipboard");
}

static void cut_selection(GtkTextView *view, gpointer data)
{
    g_signal_emit_by_name(view, "copy-clipboard");
    gtk_text_buffer_delete_selection(((TextViewer *)data)->text, TRUE,
                                     gtk_text_view_get_editable(view));
    gtk_text_view_scroll_mark_onscreen(
        view, gtk_text_buffer_get_insert(((TextViewer *)data)->text));
    g_signal_stop_emission_by_name(view, "cut-clipboard");
}

static void wrap_toggled(GtkToggleButton *b, gpointer data)
{
    settings.wrap_text = gtk_toggle_button_get_active(b);
    settings_save();
    gtk_text_view_set_wrap_mode(((TextViewer *)data)->view,
                                settings.wrap_text ? GTK_WRAP_WORD_CHAR
                                                   : GTK_WRAP_NONE);
}

static void text_stop(Viewer *base)
{
    TextViewer *v = (TextViewer *)base;
    g_signal_handlers_disconnect_by_data(v->text, v);
    text_file_free(g_steal_pointer(&v->file));
    save_ended(v, false);
}

static void text_free(Viewer *base)
{
    TextViewer *v = (TextViewer *)base;
    g_free(v->rescued);
    g_free(v);
}

Viewer *text_viewer_new(Explorer *ex, const char *path)
{
    TextViewer *v = g_new0(TextViewer, 1);
    GtkWidget *back, *end, *wrap, *look, *status = hbox(8);
    GtkWidget *scroll = gtk_scrolled_window_new(), *overlay = gtk_overlay_new();
    viewer_base_init(&v->base, ex, path);
    v->base.close = text_close;
    v->base.save = text_save;
    v->base.rescue = text_rescue;
    v->base.key = text_key;
    v->base.stop = text_stop;
    v->base.free = text_free;
    v->file = text_file_new(v->base.vault, path);
    v->base.page = vbox(0);

    v->title = label_new("", "heading");
    gtk_widget_set_margin_start(v->title, 6);
    back = icon_button(ICON("back"), "Back to the files", NULL);
    g_signal_connect(back, "clicked", G_CALLBACK(leave_clicked), v);
    GtkWidget *bar = toolbar_new(back, v->title, &end);
    v->save = text_button("Save", "suggested");
    gtk_widget_set_valign(v->save, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_end(v->save, 6);
    gtk_widget_set_tooltip_text(v->save, "Ctrl+S");
    g_signal_connect(v->save, "clicked", G_CALLBACK(save_clicked), v);
    look = icon_button(ICON("search"), "Find (Ctrl+F)", NULL);
    g_signal_connect(look, "clicked", G_CALLBACK(find_clicked), v);
    wrap = gtk_toggle_button_new();
    gtk_button_set_child(GTK_BUTTON(wrap), icon_new(ICON("wrap"), 16));
    gtk_widget_add_css_class(wrap, "flat");
    gtk_widget_add_css_class(wrap, "icon");
    gtk_widget_set_valign(wrap, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(wrap, "Wrap long lines");
    box_add(end, v->save, look, wrap, NULL);

    v->view = GTK_TEXT_VIEW(gtk_text_view_new());
    v->text = gtk_text_view_get_buffer(v->view);
    v->base.content = GTK_WIDGET(v->view);
    gtk_widget_add_css_class(GTK_WIDGET(v->view), "editor");
    g_autofree char *name = g_path_get_basename(path);
    name_widget(GTK_WIDGET(v->view), name);
    gtk_text_view_set_left_margin(v->view, 20);
    gtk_text_view_set_right_margin(v->view, 20);
    gtk_text_view_set_top_margin(v->view, 10);
    gtk_text_view_set_bottom_margin(v->view, 80);
    gtk_text_view_set_editable(v->view, FALSE);
    gtk_text_view_set_input_hints(v->view,
                                  GTK_INPUT_HINT_NO_EMOJI | GTK_INPUT_HINT_PRIVATE);
    g_signal_connect(v->view, "copy-clipboard", G_CALLBACK(copy_selection), v);
    g_signal_connect(v->view, "cut-clipboard", G_CALLBACK(cut_selection), v);
    g_signal_connect(v->text, "modified-changed", G_CALLBACK(modified_changed), v);
    g_signal_connect(v->text, "changed", G_CALLBACK(changed), v);
    g_signal_connect(v->text, "notify::cursor-position", G_CALLBACK(cursor_moved), v);
    g_signal_connect(wrap, "toggled", G_CALLBACK(wrap_toggled), v);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(wrap), settings.wrap_text);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(v->view));
    gtk_widget_set_vexpand(scroll, TRUE);
    v->spinner = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(v->spinner));
    gtk_widget_set_size_request(v->spinner, 32, 32);
    gtk_widget_set_halign(v->spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->spinner, GTK_ALIGN_CENTER);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), scroll);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->spinner);

    v->findbar = find_bar_new("Find in this text", find, v);
    v->info = label_new("", "caption");
    gtk_widget_add_css_class(v->info, "numeric");
    gtk_widget_add_css_class(status, "statusbar");
    gtk_box_append(GTK_BOX(status), v->info);
    box_add(v->base.page, bar, find_bar_widget(v->findbar), overlay, status, NULL);
    update_state(v);
    text_file_load(v->file, show_loaded, v);
    return &v->base;
}
