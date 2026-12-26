/* TuxFS - what the parts of the GTK front end share.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_UI_H
#define TUXFS_UI_H

#include <gtk/gtk.h>

#include "app/files.h"
#include "app/front.h"

#define ICON(name) "tuxfs-" name "-symbolic"

/* ======================================================================== */
/* theme.c                                                                   */
/* ======================================================================== */

extern const char *const accent_names[];

void theme_init(void);
void theme_apply(void);

/* ======================================================================== */
/* widgets.c                                                                 */
/* ======================================================================== */

/* A width made for text of the usual size, for the size it has on this desktop. */
int        scaled(int px);
/* How high a dialog may get on the screen of the main window. */
int        dialog_max_height(void);
/* What a screen reader calls it. */
void       name_widget(GtkWidget *w, const char *name);
/* Every window needs this for its icon on Wayland. */
void       window_with_icon(GtkWidget *window);
GtkWidget *icon_new(const char *name, int size);
GtkWidget *icon_button(const char *icon, const char *tooltip,
                       const char *action);
GtkWidget *text_button(const char *label, const char *css_class);
GtkWidget *label_new(const char *text, const char *css_class);
GtkWidget *wrapped_label(const char *text, const char *css_class);
GtkWidget *hbox(int spacing);
GtkWidget *vbox(int spacing);
GtkDragSource *drag_source_add(GtkWidget *w, GdkDragAction actions);
void       box_add(GtkWidget *box, ...) G_GNUC_NULL_TERMINATED;
/* A header bar with the buttons of the window. The main window has two of them side
 * by side, for the list of vaults and for the page, unless one of these is hidden. */
typedef enum { HEADER_ALONE, HEADER_LIST, HEADER_PAGE } HeaderKind;
GtkWidget *header_new(HeaderKind kind);
/* The same for contents that use the whole width: first is put before middle,
 * which gets all the space that is left. Further widgets go into *end. */
GtkWidget *toolbar_new(GtkWidget *first, GtkWidget *middle, GtkWidget **end);
/* A dialog of the desktop for files or folders. It starts where the last one led
 * to, which is only known until the program ends. accept may be NULL. */
GtkFileDialog *file_dialog_new(const char *title, const char *accept);
void       file_dialog_led_to(GFile *chosen, bool next_to_it);
GtkWidget *menu_button(const char *icon, const char *tooltip, GMenuModel *menu);
void       menu_add(GMenu *m, const char *label, const char *action, const char *accel);
void       menu_section(GMenu *m, GMenu *section);     /* takes it; not if it is empty */
void       menu_add_general(GMenu *m);     /* what the menu of each page ends with */
/* The same with a menu that is made anew each time it opens. */
typedef GMenuModel *(*MenuFunc)(gpointer data);
GtkWidget *live_menu_button(const char *icon, const char *tooltip,
                            MenuFunc func, gpointer data);
/* Label on the left, control on the right, optional explanation below. */
GtkWidget *row_new(const char *title, const char *subtitle, GtkWidget *control);
GtkWidget *card_new(void);              /* a box with a background for rows */

/* labels end with NULL. The last button is the default one, unless it destroys
 * something: then it is the first. response is the index of the one pressed, or
 * -1. extra (may be NULL) goes below the text and is still alive during the
 * callback. */
typedef void (*DialogFunc)(int response, GtkWidget *extra, gpointer data);
typedef enum { DIALOG_NORMAL, DIALOG_DESTRUCTIVE } DialogStyle;
GtkWindow *dialog_show(GtkWidget *parent, const char *title, const char *body,
                       GtkWidget *extra, const char *const *labels,
                       DialogStyle style, DialogFunc func, gpointer data);
/* Another button for Return. */
void       dialog_set_default(GtkWindow *dialog, int response);
/* Closes the dialogs that belong to something, as if cancelled. At first, that is the
 * parent. */
void       dialogs_dismiss(gconstpointer owner);
void       dialog_set_owner(GtkWindow *dialog, gconstpointer owner);
/* Asks for a name; func gets NULL when cancelled. The first select characters
 * of initial are selected. */
typedef void (*PromptFunc)(const char *text, gpointer data);
void       prompt_show(GtkWidget *parent, const char *title, const char *initial,
                       int select, const char *ok, PromptFunc func, gpointer data);

/* A bar for finding text in what a viewer shows, hidden at first. step is 0 when
 * something else is looked for, 1 for the next and -1 for the previous match. It is
 * freed with its widget. */
typedef struct FindBar FindBar;
typedef void (*FindFunc)(const char *text, int step, gpointer data);
FindBar   *find_bar_new(const char *hint, FindFunc func, gpointer data);
GtkWidget *find_bar_widget(FindBar *b);
bool       find_bar_is_open(FindBar *b);
void       find_bar_open(FindBar *b);
/* The keyboard goes to w then. */
void       find_bar_close(FindBar *b, GtkWidget *w);
void       find_bar_step(FindBar *b, int step);
void       find_bar_say(FindBar *b, const char *text);

GtkWidget *viewer_button(const char *icon, const char *tooltip);
/* Whether a key belongs to the button that has the focus. */
bool       is_button_key(guint key, GdkModifierType state);

/* Controls on top of a picture or a film. With hiding set, they go away when
 * the pointer rests. */
typedef struct Osd Osd;
Osd *osd_new(GtkOverlay *overlay, guint seconds);
void osd_add(Osd *o, GtkWidget *part, GtkAlign halign, GtkAlign valign);
void osd_set_hiding(Osd *o, bool hiding);
void osd_wake(Osd *o);
void osd_free(Osd *o);

/* Copies text for the time being: it is taken back after some seconds (0: never), and by
 * clipboard_forget() for the same owner. Asks clipboard managers not to keep it. */
void clipboard_set_secret(const char *text, gconstpointer owner, guint seconds);
void clipboard_forget(gconstpointer owner);

/* ======================================================================== */
/* explorer.c                                                                */
/* ======================================================================== */

typedef struct Explorer Explorer;

GtkWidget  *explorer_new(TfVault *tv);
Explorer   *explorer_of(GtkWidget *page);
/* After a change to what the lists show. */
void        explorer_settings_changed(Explorer *ex);
void        explorer_close_viewer(Explorer *ex);
void        explorer_focus(Explorer *ex);       /* gives it the keyboard */
/* Regular files of a kind in the order shown, for flipping through them. */
GPtrArray  *explorer_playlist(Explorer *ex, FileKind kind);
TfVault    *explorer_vault(Explorer *ex);
/* Lets files be dropped on w, to go into the folder that is open in this vault. */
void        explorer_accept_drops(GtkWidget *w, TfVault *tv);
/* Keys the focused widget left alone; with early set, before it gets them. */
bool        explorer_key(Explorer *ex, guint key, GdkModifierType state,
                         bool early);

const char *file_kind_icon(FileKind k);

/* ======================================================================== */
/* viewers                                                                   */
/* ======================================================================== */

typedef struct Viewer Viewer;
struct Viewer {
    int        refs;
    bool       gone;                /* left already; only references remain */
    GtkWidget *page;                /* a reference */
    GtkWidget *content;             /* the part of it that gets the keyboard */
    Explorer  *ex;                  /* not to be used once gone */
    Vault     *vault;               /* a reference */
    char      *path;
    bool       unsaved;
    /* Optional: may ask about unsaved changes, then calls viewer_leave(). */
    void     (*close)(Viewer *v);
    /* Both for viewers that set unsaved, see front_save() and front_rescue(). */
    void     (*save)(Viewer *v, SavedFunc func, gpointer data);
    char    *(*rescue)(Viewer *v);
    /* Optional: whether a key (in lower case) was of use. With early_keys it
     * comes here before the focused widget. */
    bool     (*key)(Viewer *v, guint key, GdkModifierType state);
    bool       early_keys;
    void     (*stop)(Viewer *v);    /* optional: ends all that runs, at once */
    void     (*free)(Viewer *v);    /* after the last reference is dropped */
};
/* For callbacks that may come after the viewer was left. Main thread only. */
Viewer *viewer_ref(Viewer *v);
void    viewer_unref(Viewer *v);

Viewer *image_viewer_new(Explorer *ex, const char *path);
Viewer *text_viewer_new(Explorer *ex, const char *path);
Viewer *media_viewer_new(Explorer *ex, const char *path, bool video);
Viewer *pdf_viewer_new(Explorer *ex, const char *path);
/* Back to the list of files. */
void    viewer_leave(Viewer *v);
void    viewer_base_init(Viewer *v, Explorer *ex, const char *path);
Viewer *explorer_viewer(Explorer *ex);          /* the one that is open, or NULL */
GdkPixbuf *image_decode(GBytes *data, int max_size, GError **error);

/* ======================================================================== */
/* window.c, forms.c, prefs.c, keys.c                                        */
/* ======================================================================== */

GtkWindow  *main_window(void);
void        main_window_new(GtkApplication *app);
/* For viewers: it ends with them. */
void        main_window_fullscreen(bool on);
void        main_window_end_fullscreen(void);
void        main_window_toggle_fullscreen(void);
bool        main_window_is_fullscreen(void);
void        main_window_remember(void);
void        main_window_hide(void);
void        add_existing_show(void);
void        add_file_show(void);
void        prefs_show(void);
void        prefs_refresh(void);                /* if a setting was changed elsewhere */
void        keys_show(void);
/* Shows or hides the list of vaults. */
void        main_window_toggle_list(void);
/* Lets w be visible only while the list of vaults is not, or with for_list, only
 * while the list is the only thing visible. */
void        main_window_stand_in(GtkWidget *w, bool for_list);
/* The same for windows that are not very small. */
void        main_window_if_roomy(GtkWidget *w);
/* A button for the list, for while it is hidden. */
GtkWidget  *list_button(void);
void        main_window_lock(void);             /* the vault that is shown */
/* Actions "v.*" on a vault, as offered in its menus. */
GMenuModel *vault_menu(TfVault *tv);
Explorer   *main_window_explorer(TfVault *tv);  /* NULL while locked */

#endif
