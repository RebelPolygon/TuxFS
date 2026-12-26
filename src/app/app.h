/* TuxFS - what all front ends share: everything about vaults that is not drawn.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * It runs on GLib's main loop, which Qt uses as well. Where it wants something from the
 * window, it calls what is declared in front.h. What is not said to be for threads is only
 * for the main one. */
#ifndef TUXFS_APP_H
#define TUXFS_APP_H

#include <gio/gio.h>
#include <stdbool.h>

#include "core/drive.h"
#include "core/mount.h"
#include "core/ops.h"
#include "core/pack.h"
#include "core/repair.h"
#include "core/vault.h"

G_BEGIN_DECLS

/* ======================================================================== */
/* settings.c                                                                */
/* ======================================================================== */

typedef enum { THEME_SYSTEM, THEME_LIGHT, THEME_DARK, THEME_BLACK } ThemeMode;
typedef enum { SORT_NAME, SORT_SIZE, SORT_DATE } SortKey;
typedef enum { REPEAT_ALL, REPEAT_ONE, REPEAT_OFF } RepeatMode;

/* How the icon in the system tray looks. PANEL: in one colour, that of the panel it is in. */
typedef enum { TRAY_OFF, TRAY_COLOUR, TRAY_PANEL, TRAY_WHITE, TRAY_BLACK } TrayLook;
extern const char *const tray_looks[];      /* for choosing one of them; NULL ends the list */

typedef struct {
    int   theme, accent;            /* ThemeMode, index into accent_names */
    int   sort_key;                 /* SortKey */
    bool  sort_descending, folders_first;
    bool  grid, folder_sizes, thumbnails;
    bool  details;                  /* size or number of items below the name */
    bool  search_regex;
    bool  wrap_text;
    int   repeat;                   /* RepeatMode */
    int   volume;                   /* percent */
    bool  ask_to_wipe;              /* the originals, after files were imported */
    /* DroidFS's "unsafe features": ways for decrypted data to leave the app */
    bool  allow_export, allow_open_with, allow_mount, allow_saved_keys;
    bool  remove_traces;
    int   idle_minutes;             /* 0 = never */
    bool  lock_on_screen_lock, lock_on_suspend, stay_for_mounted;
    int   tray;                     /* TrayLook */
    bool  stay_in_tray;             /* when the window is closed while a vault is open */
    char *mount_dir;                /* "" = ~/Vaults */
    int   width, height;
    bool  maximized, sidebar;
    bool  intro_seen;
    bool  traces_known;             /* what opening with other programs means */
    /* Only for the Qt front end */
    bool  qt_menubar;               /* as in many Qt programs, it can be hidden */
    int   qt_zoom;                  /* size of icons, 0 to 12 */
    int   qt_list_width;            /* 0: as wide as the vaults need it */
} Settings;

extern Settings settings;

void  settings_load(void);
void  settings_save(void);         /* soon */
void  settings_save_now(void);     /* if that is still to be done */
void  settings_watch(void);        /* for rules that are changed in another TuxFS */
void  settings_tell(void);         /* a rule was changed: all that depends on it follows */
char *config_path(const char *file);    /* in ~/.config/tuxfs */
/* Around reading and writing a file there, as several TuxFS can run. */
int   config_lock(void);
void  config_unlock(int lock);
void  config_watch(const char *file, void (*changed)(void));
/* The folder of a portable copy, which keeps its settings to itself, or NULL. */
const char *portable_home(void);
char *state_path(void);                 /* ~/.local/share/tuxfs */
/* A file that only matters while the computer is on. It does not get to the disk. */
char *run_path(const char *file);

/* ======================================================================== */
/* util.c                                                                    */
/* ======================================================================== */

/* Runs work in a thread and then done in the main thread. done has to free data:
 * reference counts and widgets in it are not safe to touch anywhere else. */
typedef void (*AsyncFunc)(gpointer data);
void run_async(AsyncFunc work, AsyncFunc done, gpointer data);

/* A line that goes away by itself; while the window is hidden, a notification. */
void toast(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
/* Something to be read, with an "OK". */
void tell(const char *title, const char *body);
/* A notification that brings the window back when it is clicked. */
GNotification *note_new(const char *title);

/* For any thread: */
char *format_size(guint64 bytes);
char *format_time(gint64 unix_seconds);
const char *format_items(guint n, char buf[32]);        /* "1 item", "12 items" */
char *display_name(const char *raw);    /* valid UTF-8, for showing only */
/* The text for the family that this distribution belongs to: packages have other names. */
const char *by_system(const char *debian, const char *fedora, const char *arch,
                      const char *other);
/* What a failed vault_...() call means, short or with what can be done. */
const char *error_text(int error);
const char *error_advice(int error);
char *home_relative(const char *path);  /* ~/Documents/... */

/* ======================================================================== */
/* vaults.c - the saved vaults and their state                               */
/* ======================================================================== */

#define TF_TYPE_VAULT (tf_vault_get_type())
G_DECLARE_FINAL_TYPE(TfVault, tf_vault, TF, VAULT, GObject)

/* Emits "changed" whenever anything below does. */
struct _TfVault {
    GObject   parent;
    char     *id, *path, *name;
    VaultType type;
    bool      packed;               /* path is a file, not a folder */
    int       repair;               /* per cent of repair data to keep; 0 = none */
    bool      has_saved_key, open_at_start, read_only, mount_on_unlock;
    char     *mount_point;          /* NULL = the default place */
    /* State */
    Vault    *vault;                /* NULL while locked */
    Mount    *mount;                /* of the whole vault */
    GPtrArray *opened;              /* see opened.c */
    guint     opening;              /* what opened.c does with it at the moment */
    bool      busy;                 /* being unlocked, locked or mounted */
    bool      closing;              /* being locked: nothing may be opened any more */
    gint64    wanted;               /* another TuxFS waits for it, until then (monotonic) */
    bool      told;                 /* the user knows why it could not be locked */
    guint     claims;               /* see vault_claim() */
    int       claim;
    gpointer  handover;
    gint64    since;                /* monotonic time of unlocking */
    /* What takes so long while busy, or NULL, and how much of it is done. The
     * numbers are set by another thread. */
    const char *step;
    gint      step_done, step_total;
};

GListModel *vaults(void);           /* of TfVault */
void        vaults_load(void);
void        vaults_save(void);
void        vaults_save_now(void);  /* if that did not work the last time */
void        vaults_watch(void);     /* for what another TuxFS changes in the list */
/* Where vaults have their encrypted files, and with mounted, only those of open vaults
 * and the folders they are mounted on. NULL-terminated. */
char      **vaults_places(bool mounted);
/* The vault that is mounted there, and in *inner the path within it. */
TfVault    *vaults_mounted_at(const char *path, char **inner);
/* Whether other programs can get at something in it. */
bool        vault_is_out(TfVault *tv);
char       *vault_users(TfVault *tv);       /* the names of those that do: "mpv, kate" */
const char *has_or_have(const char *users);
/* Whether they still work with it. Of some programs in a sandbox, that cannot be told: yes. */
bool        vault_in_use(TfVault *tv);
/* Where vaults are mounted unless they have a place of their own, and an unused folder with
 * this name, or almost, in there; the latter for any thread */
char       *mount_base(void);
char       *mount_place(const char *base, const char *name);
TfVault    *vaults_find_path(const char *path);
TfVault    *vaults_add(const char *path, VaultType type, bool packed,
                       const char *name);
void        vaults_remove(TfVault *tv);
void        tf_vault_changed(TfVault *tv);
guint       vaults_open_count(void);
/* Whether any is mounted, and the names of those in *names, which may be NULL. */
bool        vaults_mounted(char **names);

/* All of these work in the background and call back in the main thread. func
 * may be NULL. */
typedef void (*VaultFunc)(TfVault *tv, GError *error, gpointer data);

/* password NULL: use the saved key. */
void tf_vault_unlock(TfVault *tv, const char *password, bool save_key,
                     VaultOpenFlags flags, VaultFunc func, gpointer data);
/* Takes over the key (after vault_create()). */
void tf_vault_unlock_with_key(TfVault *tv, VaultKey *key, bool save_key,
                              VaultFunc func, gpointer data);
/* Without these, the vault stays open if programs use its mounted folder
 * (G_IO_ERROR_BUSY), or if changes cannot be written (VAULT_ERROR_UNWRITTEN). */
typedef enum { LOCK_FORCE = 1 << 0, LOCK_DISCARD = 1 << 1 } LockFlags;
void tf_vault_lock(TfVault *tv, LockFlags flags, VaultFunc func, gpointer data);
void tf_vault_mount(TfVault *tv, VaultFunc func, gpointer data);
void tf_vault_unmount(TfVault *tv, bool force, VaultFunc func, gpointer data);
/* Before the program ends; does not return until everything is written. */
void vaults_lock_all_now(void);
/* Writes what a crash kept from getting into the files of packed vaults. */
void vaults_recover(void);
/* Takes away the folders of mounted vaults whose TuxFS was killed. */
void mounts_recover(void);
/* The folder with the encrypted files, for a packed vault that is unlocked its
 * working copy. */
char *tf_vault_dir(TfVault *tv);

/* Adds the vault at this path and shows it. If there is none, that is said. */
void vaults_add_path(const char *path);
/* All vaults among these GFiles. Whether there were any. */
bool vaults_add_files(GSList *files);
void vault_forget_key(TfVault *tv);     /* the saved one */
void vault_rename_to(TfVault *tv, const char *name);

/* ======================================================================== */
/* claim.c - several TuxFS, and only one of them has a vault open            */
/* ======================================================================== */

/* For as long as something is done with its files. Can be nested. VAULT_ERROR_IN_USE:
 * another one has it. */
bool vault_claim(TfVault *tv, GError **error);
void vault_release(TfVault *tv);
/* Asks whether the other one should lock it. If so, it is unlocked here then. */
void vault_offer_handover(TfVault *tv);
void vault_hand_over(GVariant *path);       /* the other one was asked to */
void vault_stop_waiting(TfVault *tv);       /* for the other one */

/* ======================================================================== */
/* actions.c - what can be done with a vault                                 */
/* ======================================================================== */

typedef struct {
    const char *name;               /* for vault_act(); NULL: a line between groups */
    const char *label;
    bool        has_check, checked;
} VaultAction;
/* What there is to do now, as a menu shows it. Free with g_array_unref(). */
GArray *vault_actions(TfVault *tv);
void    vault_act(TfVault *tv, const char *name);
/* The names of all there are; NULL after the last one. */
const char *vault_action_name(guint i);
/* Whether it switches something, and if that is on. */
bool    vault_action_is_on(TfVault *tv, const char *name, bool *on);

/* What the user should know about an open vault. */
typedef enum { NOTE_MOUNTED, NOTE_UNWRITTEN, NOTE_OLDER, NOTE_DAMAGED } NoteKind;
typedef struct {
    NoteKind    kind;
    char       *text;
    /* For vault_act(), up to two buttons; or NULL. */
    const char *actions[2], *labels[2];
} VaultNote;
GPtrArray *vault_notes(TfVault *tv);    /* of VaultNote */

/* Tells what went wrong. If the user can overrule it, asks, and tries again then. */
void vault_tell_error(TfVault *tv, const GError *error);
/* If unlocking ends with such an error, the password is needed again: see front_retry(). */
bool vault_can_overrule(const GError *error);
/* Whether a locked vault is where it should be. */
bool vault_is_there(TfVault *tv);
/* Mounts it if necessary, then opens the folder. */
void vault_open_folder(TfVault *tv);
/* The same for a file in it, with a program the user chooses. */
void vault_open_file(TfVault *tv, const char *path);

/* ======================================================================== */
/* opened.c - single files that other programs work with                     */
/* ======================================================================== */

/* The file can be seen in a folder of its own, and the user chooses a program for it. */
void       opened_add(TfVault *tv, const char *path);
void       opened_end_all(TfVault *tv);     /* asks if they are in use */
char      *opened_names(TfVault *tv);       /* “film.mp4”, or "2 files" */
void       opened_each(TfVault *tv, void (*func)(Mount *m, gpointer data), gpointer data);
/* For locking: takes them all away from the vault, ends them in a thread, and gives back what
 * could not be ended. now: see traces_remove() */
GPtrArray *opened_take(TfVault *tv);
void       opened_finish(TfVault *tv);      /* before the program ends */
bool       opened_end(GPtrArray *all, bool force, GError **error);
void       opened_return(TfVault *tv, GPtrArray *all, bool now);

/* ======================================================================== */
/* packed.c - vaults in one file; for use in threads                         */
/* ======================================================================== */

char *packed_dir(const char *id);
/* Makes the working copy, after checking the secret if one is given. key then
 * receives what vault_open() takes. damaged: only open it for reading, as something is
 * missing. notice: something the user should know, or NULL. secret, key, p and notice may
 * be given as NULL. */
bool  packed_prepare(const char *file, const char *id, const char *name,
                     const VaultSecret *secret, VaultKey *key, const Progress *p,
                     bool *damaged, char **notice, GError **error);
/* The vault was locked, with all changes written to the working copy. */
void  packed_closed(const char *id);
/* Writes the file if there were changes, and removes the working copy. If that
 * fails, the copy stays and packed_prepare() goes on with it. */
bool  packed_finish(const char *file, const char *id, const char *name, int repair,
                    const Progress *p, char **notice, GError **error);
/* A folder with nothing but the config, to be removed with packed_remove(). */
char *packed_config(const char *file, const char *id, GError **error);
void  packed_remove(char *dir);     /* and frees dir */
/* A new, empty place for making a vault that is going to be packed. */
char *packed_new_place(void);
/* Whether there is a working copy with changes that are not in the file. If it is
 * unfinished, it has to be unlocked once before packed_finish(). */
typedef enum { PACKED_NOTHING, PACKED_WAITING, PACKED_UNFINISHED } PackedState;
PackedState packed_state(const char *id, VaultType type);
void  packed_discard(const char *id);

/* ======================================================================== */
/* work.c - creating vaults, passwords, recovery keys                        */
/* ======================================================================== */

/* The forms for these stay open until func is called, and also after that if there was an
 * error. What else has to be said, is said. */

typedef struct {
    const char *name;
    const char *folder;             /* where it goes */
    bool        packed;             /* into one file */
    const char *password;
    VaultType   type;
    const char *cipher;             /* one of vault_ciphers(type) */
    bool        plaintext_names, save_key;
    int         repair;             /* per cent of repair data; 0 = none */
} NewVault;
/* The path it would get. NULL: it needs another name. */
char *vault_place(const char *folder, const char *name, bool packed);
/* recovery: the key to be shown to the user now, or NULL. The vault is being unlocked.
 * error: G_IO_ERROR_INVALID_FILENAME if the name is to blame. */
typedef void (*MadeFunc)(TfVault *tv, const char *recovery, GError *error, gpointer data);
void vault_make(const NewVault *n, MadeFunc func, gpointer data);

/* result: only for the recovery key */
typedef void (*WorkFunc)(TfVault *tv, const char *result, GError *error, gpointer data);
void vault_ask_recovery_key(TfVault *tv, const char *password, WorkFunc func,
                            gpointer data);
void vault_set_password(TfVault *tv, const char *old, const char *password, WorkFunc func,
                        gpointer data);
void vault_reset_with_key(TfVault *tv, const char *recovery_key, const char *password,
                          WorkFunc func, gpointer data);

/* A rough guess at how hard a password is to guess, from 0 to 1 in *part, and what to
 * say about it. */
typedef enum { PASSWORD_WEAK, PASSWORD_FAIR, PASSWORD_GOOD } PasswordLevel;
const char *password_judge(const char *password, double *part, PasswordLevel *level);

/* ======================================================================== */
/* care.c - repair data, and moving between folder and file                  */
/* ======================================================================== */

/* Per cent of the size to choose from, beginning with 0 for none and ending with -1. */
extern const int repair_amounts[];
/* false: it is still being worked on, which was said. */
bool  repair_can_choose(TfVault *tv);
/* What to say about it. have: there is some already. Free the text. */
char *repair_about(TfVault *tv, bool *have);
void  repair_choose(TfVault *tv, int percent);
/* These ask, tell and show the results themselves. */
void  repair_check(TfVault *tv);
void  vault_to_file(TfVault *tv);
void  vault_to_folder(TfVault *tv);
/* After locking: brings the repair data up to date if the user wants that. */
void  repair_after_lock(TfVault *tv);

/* ======================================================================== */
/* keyring.c - blocking, for use in threads                                  */
/* ======================================================================== */

bool keyring_store(const char *id, const char *label, const uint8_t *key,
                   size_t len, GError **error);
/* false without an error: there is none. key is secret_new(VAULT_MAX_KEY). */
bool keyring_load(const char *id, VaultKey *key, GError **error);
bool keyring_delete(const char *id, GError **error);

/* ======================================================================== */
/* guard.c - locks vaults when nobody is looking                             */
/* ======================================================================== */

void guard_init(void);
void guard_activity(void);          /* a vault is used */
void guard_input(void);             /* the user did something in the window */
/* The program ends without having asked: keeps texts that are not saved, then locks
 * everything. */
void guard_end(void);

/* ======================================================================== */
/* leave.c - locking on request, and quitting                                */
/* ======================================================================== */

typedef enum { LEAVE_STAY, LEAVE_HIDE, LEAVE_QUIT } LeaveThen;
/* Locks these vaults, asking about whatever would be lost. If the user agrees with all
 * of it, the window is hidden or the program ends then. */
void leave(TfVault *const *tvs, guint n, LeaveThen then);
/* Goes on once this one is locked. */
void leave_then(TfVault *tv, void (*after)(TfVault *tv));

/* The usual ways to do so: */
void leave_all(LeaveThen then);         /* all that are open; asks before it quits */
void leave_at_once(void);               /* quits; the user has agreed to that already */
void leave_window(void);                /* the window gets closed */

/* ======================================================================== */
/* background.c - going on without a window                                  */
/* ======================================================================== */

/* If a mounted vault makes that useful, else false. Until it is back, the program ends when
 * nothing is mounted any more. quietly: nobody has closed the window. */
bool background_begin(bool quietly);
/* If there is an icon in the system tray, by which the user finds it again, else false. All
 * stays as it is. */
bool background_to_tray(void);
void background_end(void);
bool background_is_on(void);

/* ======================================================================== */
/* tray.c - an icon in the system tray                                       */
/* ======================================================================== */

void tray_init(void);
void tray_refresh(void);            /* soon; whenever something has changed that it shows */
void tray_progress(int percent);    /* of all that runs; -1: nothing does */
const char *tray_about(void);       /* what the settings say about it */
bool tray_is_there(void);           /* ours can be seen */
bool tray_has_place(void);          /* this desktop shows such icons, or did a moment ago */

/* ======================================================================== */
/* traces.c - what other programs remember of a mounted vault                */
/* ======================================================================== */

/* Removes preview pictures and entries in the list of recently used files that
 * belong to a folder which was mounted from then on (seconds since 1970; with 0,
 * nothing happens). now: before returning, else in the background. */
void traces_remove(const char *folder, gint64 since, bool now);
void traces_finish(void);           /* before the program ends */
/* The same for single files that were deleted, in the background. */
void traces_forget(char *const *paths);

/* ======================================================================== */
/* launcher.c - how the desktop knows this program                           */
/* ======================================================================== */

/* What starts it, as "Exec" wants it, or NULL if that cannot be relied on: a portable copy
 * may be on a drive that is not always there. */
char *app_command(void);
/* The id that windows need to have on Wayland, so that they get the program's icon. It can be
 * another one after launcher_set(). png: the file with it, only needed the first time */
const char *app_window_id(const void *png, gsize len);
/* An entry in the applications menu, for an AppImage. */
bool launcher_possible(void);
bool launcher_get(void);
bool launcher_set(bool on, GError **error);
void launcher_refresh(void);        /* if the AppImage has moved */

/* ======================================================================== */
/* autostart.c                                                               */
/* ======================================================================== */

bool autostart_possible(void);      /* false for portable copies */
bool autostart_get(void);
bool autostart_set(bool on, GError **error);
void autostart_refresh(void);       /* if the program has moved */

/* ======================================================================== */
/* activity.c - running file operations                                      */
/* ======================================================================== */

/* What a front end shows of one, see front_activity_begin(). */
typedef struct {
    const char *what;               /* "Importing 3 items", "Importing “film.mkv”" */
    double      part;               /* 0 to 1; -1: it is not known yet how much there is */
    char       *detail;             /* "1.2 GB of 4.0 GB" */
    char       *rest;               /* "210 MB/s · 2 minutes left"; "" at first */
    char       *file;               /* that is worked on now, if there are several; or NULL */
    gpointer    front;              /* for the front end's own use */
} ActivityView;
void activity_stop(ActivityView *a);    /* does not wait */

/* paths is NULL-terminated and copied. what is shown while it runs. */
void activity_start(OpKind kind, TfVault *from, char *const *paths, TfVault *to,
                    const char *dest, const char *what);
/* Any other work. It runs in a thread; done comes afterwards in any case, and is
 * the one to free data. optional: it may be ended by activity_yield(). target: see op_run().
 * false: it did not begin, as another TuxFS has the vault, which was said; done does not come
 * then. */
typedef void (*ActivityWork)(const Progress *p, gpointer data);
typedef void (*ActivityDone)(bool cancelled, gpointer data);
bool activity_run(TfVault *tv, const char *what, bool optional, const char *target,
                  ActivityWork work, ActivityDone done, gpointer data);
bool activity_running(TfVault *tv); /* NULL: any */
/* Whether one waits for the answer to a question. */
bool activity_waits(TfVault *tv);
void activity_cancel(TfVault *tv);  /* and wait; NULL: all */
/* Cancels what is optional. false: something else still runs. */
bool activity_yield(TfVault *tv);
/* To be called when a text was changed or saved, as operations do themselves: keeps the
 * user from logging out by accident. */
void something_to_lose(void);

/* ======================================================================== */
/* start.c - start and end of the program                                    */
/* ======================================================================== */

/* First thing in main(). id: what the icon and the .desktop file of this program are
 * called */
void app_prepare(const char *id);
const char *app_icon(void);
/* Prints the version if that is all that is wanted. */
bool app_only_version(int argc, char **argv);
/* The program as a GApplication, for g_application_run() or something like it.
 * type: G_TYPE_APPLICATION or one derived from it */
GApplication *app_new(GType type);
void app_show(void);                /* brings the window back, or to the front */

G_END_DECLS

#endif
