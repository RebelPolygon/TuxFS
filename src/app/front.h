/* TuxFS - what the shared part wants from a front end.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each front end has all of these functions. What is not said to be for threads is only
 * called in the main one. */
#ifndef TUXFS_FRONT_H
#define TUXFS_FRONT_H

#include "app.h"
#include "files.h"

G_BEGIN_DECLS

/* ---- the program and its window ---- */

/* The program starts: makes the window, which is shown later. The settings and the list of
 * vaults are there already. */
void front_start(GApplication *app);
void front_show(void);              /* the window, in front of others */
/* With this, the next front_show() may do so. Wayland does not allow it just like that. */
void front_token(const char *token);
void front_prefs(void);             /* shows the settings */
void front_hide(void);              /* and what is open besides it, such as the settings */
/* Whether a dialog waits for an answer, maybe without the window. */
bool front_has_dialogs(void);
bool front_has_focus(void);         /* the user is working in one of our windows */
void front_end(void);               /* ends the program; asks nothing */
/* Settings were changed, maybe in another TuxFS. */
void front_settings_changed(void);
/* Something would be lost if the user logged out now, which should be prevented as far as
 * the desktop has a way for that. why: NULL if there is nothing (any more). work: the
 * computer should not go to sleep either. */
void front_hold_session(const char *why, bool work);

/* ---- messages and questions ---- */

void front_toast(const char *text);

typedef struct {
    const char      *title, *body;  /* body may be NULL */
    const char      *labels[5];     /* of the buttons, ending with NULL; the first one is
                                     * harmless, and the last one stands out */
    bool             destructive;   /* what the last one does */
    int              standard;      /* the button for Return; 0: the last one, but if it is
                                     * destructive, the first one */
    const char      *checks[2];     /* boxes to be ticked, or NULL */
    unsigned         checked;       /* a bit for each that is ticked at first */
    const char      *lines;         /* a longer text to read, or NULL */
    const char      *lines_title;   /* if set, it is hidden until this is clicked */
    const Vault     *about;         /* it is withdrawn when this vault gets locked; or NULL */
} Question;

/* response: the number of a button; -1: none, it was closed */
typedef void (*AnswerFunc)(int response, unsigned checked, gpointer data);
/* Does not wait for the answer. func may be NULL. What q points to is copied. */
gpointer front_ask(const Question *q, AnswerFunc func, gpointer data);
/* For a question that is still open: as if it had been closed. */
void     front_withdraw(gpointer question);

/* path: NULL if the user has chosen nothing */
typedef void (*ChosenFunc)(const char *path, gpointer data);
/* button may be NULL. */
void front_choose_folder(const char *title, const char *button, ChosenFunc func,
                         gpointer data);
void front_choose_new_file(const char *title, const char *name, ChosenFunc func,
                           gpointer data);

/* ---- vaults ---- */

void front_select(TfVault *tv);     /* shows it */
/* Unlocks it once more, with these flags added to those of the last time, and with the
 * password that is still in the field, or else the saved key. */
void front_retry(TfVault *tv, VaultOpenFlags flags);

typedef enum { FORM_CREATE, FORM_RENAME, FORM_PASSWORD, FORM_RECOVERY, FORM_RESET,
               FORM_REPAIR_DATA } Form;
void front_form(Form form, TfVault *tv);        /* tv: NULL for FORM_CREATE */

typedef enum { LAUNCH_OPEN, LAUNCH_CHOOSE, LAUNCH_SHOW } LaunchHow;
/* Opens a file or folder of this computer, or lets the user choose a program for it, or
 * shows it in the file manager. */
void front_launch(const char *path, LaunchHow how, bool writable);

/* It was locked: takes back what was copied out of it, if that is still on the clipboard, and
 * withdraws all questions about it. */
void front_vault_locked(const Vault *vault);

/* ---- texts of a vault that were changed, but not saved ---- */

bool  front_unsaved(TfVault *tv);
char *front_unsaved_name(TfVault *tv);          /* for a question: “notes.txt” */
/* Saves all of them. The user is told if that fails, or asked if somebody else has changed
 * a file; func learns how it ended. */
typedef void (*SavedFunc)(bool ok, gpointer data);
void  front_save(TfVault *tv, SavedFunc func, gpointer data);
/* Stores copies next to the originals, for when nobody can be asked. *kept: the names they
 * got, or NULL if there was nothing to do. false if something could not be stored. */
bool  front_rescue(TfVault *tv, char **kept);

/* ---- file operations that run ---- */

void front_activity_begin(ActivityView *a);
void front_activity_update(ActivityView *a);    /* several times a second */
void front_activity_end(ActivityView *a);
/* How far all of them are together, for the title of the window: task bars show it. -1: there
 * is nothing to tell (any more). */
void front_progress(int percent);

/* ---- pictures ---- */

/* A small picture of an image or a film, at most size pixels wide and high, in whatever form
 * the front end draws it. NULL if there is none. For use in threads. */
gpointer front_thumbnail(Vault *v, const char *path, FileKind kind, int size);
void     front_thumbnail_free(gpointer thumb);
/* The picture in a PNG file turned by 90 degrees to the right, quarters times, as another
 * PNG file. For use in threads. */
GBytes  *front_turned_png(GBytes *file, int quarters, GError **error);

G_END_DECLS

#endif
