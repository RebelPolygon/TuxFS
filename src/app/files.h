/* TuxFS - what the explorers of all front ends share: files, and lists of them.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_FILES_H
#define TUXFS_FILES_H

#include "app.h"

G_BEGIN_DECLS

/* ======================================================================== */
/* files.c - one file or folder                                              */
/* ======================================================================== */

typedef enum { FILE_FOLDER, FILE_IMAGE, FILE_VIDEO, FILE_AUDIO, FILE_TEXT,
               FILE_PDF, FILE_ARCHIVE, FILE_LINK, FILE_OTHER } FileKind;
typedef enum { THUMB_NONE, THUMB_WANTED, THUMB_READY, THUMB_FAILED } ThumbState;

#define TF_TYPE_FILE (tf_file_get_type())
G_DECLARE_FINAL_TYPE(TfFile, tf_file, TF, FILE, GObject)

/* Emits "changed" when anything that is shown of it changes. */
struct _TfFile {
    GObject     parent;
    char       *path, *name;        /* as stored in the vault */
    char       *shown;              /* name as valid UTF-8 */
    char       *place;              /* folder, for search results; or NULL */
    char       *sort_name;
    FileKind    kind;
    mode_t      mode;
    guint64     size;
    gint64      mtime;              /* nanoseconds */
    bool        size_known;
    int         items;              /* in a folder; -1 = not counted yet */
    bool        cut;                /* waits to be moved */
    ThumbState  thumb_state;
    gpointer    thumb;              /* made by front_thumbnail() */
    int         shown_by;           /* number of cells showing it */
    const Vault *owner;             /* only to compare */
};

/* For use in any thread. */
FileKind file_kind(const char *name, mode_t mode);
TfFile *tf_file_new(const char *dir, const VaultEntry *e, const char *place);

/* Takes over size and time of a newer listing; whether anything changed. */
bool    tf_file_update(TfFile *f, const TfFile *newer);
void    tf_file_changed(TfFile *f);
/* A cell starts or stops showing the file; pictures load while one does. */
void    tf_file_show(TfFile *f, Vault *vault);
void    tf_file_hide(TfFile *f);
/* Asks for the picture of a file that is shown, if there is none yet. */
void    tf_file_want_thumb(TfFile *f, Vault *vault);
/* "4.2 MB" or "12 items", as the settings demand; may be empty. Search results
 * also tell their folder if place is set. Free with g_free(). */
char   *tf_file_details(const TfFile *f, bool place);
/* Drops all pictures from a vault that gets locked. */
void    tf_files_forget(const Vault *vault);
/* By name, size or time; folders are not treated differently, see tf_file_by_folder(). */
int     tf_file_compare(const TfFile *a, const TfFile *b, SortKey by);
int     tf_file_by_folder(const TfFile *a, const TfFile *b);    /* as settings.folders_first says */

/* What opening it comes to: a kind that can be shown, after a look into the file if its name
 * does not tell. FILE_OTHER: *why tells the reason. */
FileKind tf_file_open_as(TfFile *f, Vault *v, FileKind as, const char **why);
/* Where a link leads to. NULL, after saying so, if that is not in the vault. */
TfFile  *tf_file_follow(TfFile *link, Vault *v);

/* ======================================================================== */
/* folder.c - the files in one folder, or those that a search found          */
/* ======================================================================== */

typedef struct Folder Folder;

typedef struct {
    /* folder_state(), folder_space(), or what is in the list has changed. */
    void (*changed)(gpointer data);
    /* A listing has arrived. elsewhere: of another folder than before, or instead of the
     * results of a search. select: the path of a file to be selected, or NULL */
    void (*arrived)(const char *select, bool elsewhere, gpointer data);
    /* Sizes or times are different, so the order may be, too. */
    void (*reorder)(gpointer data);
    /* A new text file was made. */
    void (*made)(TfFile *file, gpointer data);
    /* A search is over. */
    void (*found)(gpointer data);
    /* Whether the user can see it now. If not, there is less to do. */
    bool (*seen)(gpointer data);
} FolderFuncs;

Folder     *folder_new(TfVault *tv, const FolderFuncs *funcs, gpointer data);
void        folder_free(Folder *f);         /* none of these are called any more */
GListModel *folder_files(Folder *f);        /* of TfFile, in no order */
TfVault    *folder_vault(Folder *f);
const char *folder_dir(Folder *f);          /* NULL until the first listing has arrived */
const char *folder_query(Folder *f);        /* what is searched for, or NULL */
const char *folder_space(Folder *f);        /* "12 GB free" */
bool        folder_busy(Folder *f);         /* being listed, or searched */

typedef enum { FOLDER_FILES, FOLDER_LOADING, FOLDER_EMPTY, FOLDER_NOT_FOUND,
               FOLDER_UNREADABLE } FolderState;
/* What is there to be shown: files, or these two texts in their place. text may be empty. */
FolderState folder_state(Folder *f, const char **title, const char **text);
/* "3 of 12 items selected · 4 MB". Free it. */
char       *folder_status(Folder *f, const GPtrArray *selected);

/* selected: the path of the file that is selected now, or NULL. It will be selected again
 * after coming back. */
void folder_go(Folder *f, const char *dir, const char *selected);
void folder_step(Folder *f, int step, const char *selected);    /* -1: back, 1: forward */
bool folder_can_step(Folder *f, int step);
void folder_up(Folder *f);
/* As by its path bar: selects the folder that was come out of. */
void folder_go_above(Folder *f, const char *dir, const char *selected);
/* Lists it anew, and selects a file. */
void folder_show(Folder *f, const char *dir, const char *select);
void folder_refresh(Folder *f);             /* or searches once more */
/* An empty text ends the search. false: it is no regular expression. */
bool folder_search(Folder *f, const char *text, GError **error);
/* After a change to what the lists show. */
void folder_settings_changed(Folder *f);

/* These say what goes wrong. text is what the user has typed. */
typedef enum { MAKE_FOLDER, MAKE_FILE } MakeKind;
void folder_make(Folder *f, MakeKind kind, const char *text);
void folder_rename(Folder *f, const char *path, const char *text);
/* How many characters of a name to select for changing it: not those of its ending. -1: all */
int  name_without_ending(const char *shown, bool folder);

/* For all that show something of this vault. */
void folders_refresh(const Vault *vault);
void folders_mark_cut(void);        /* clip_set() does it */

/* ======================================================================== */
/* transfer.c - files on their way                                           */
/* ======================================================================== */

/* Files of a vault that were cut, copied, or are being dragged. */
typedef struct {
    gint     refs;
    TfVault *tv;
    Vault   *vault;                 /* to notice when it was locked */
    char   **paths;
    bool     cut;
} Parcel;
Parcel *parcel_new(TfVault *tv, char *const *paths, bool cut);
Parcel *parcel_ref(Parcel *p);
void    parcel_unref(Parcel *p);
/* Other programs only get something if they could see it anyway: the paths of the files in
 * the mounted folder. NULL if it is not mounted. */
char  **parcel_outside(const Parcel *p);
bool    parcel_has(const Parcel *p, const char *path);
/* Whether they can be dropped there. *move: whether that is offered, which it is not while
 * Ctrl is held; then, whether it would be done. */
bool    parcel_fits(const Parcel *p, TfVault *to, const char *dest, bool *move);
/* Copies or moves them. pasted: say so if there is nothing to do. Whether they are on
 * their way now. */
bool    parcel_deliver(const Parcel *p, TfVault *to, const char *dest, bool move, bool pasted);
/* What is on the clipboard, for as long as it is. The front end tells when that changes;
 * p may be NULL. */
void    clip_set(Parcel *p);
Parcel *clip_get(void);

/* files: of GFile. If there are vaults among them, it asks whether to open them instead. */
void    files_import(TfVault *to, GSList *files, const char *dest);
/* Dropped where no files are shown: only good for vaults. tv: the locked one that is shown
 * there, or NULL. */
void    files_dropped_outside(TfVault *tv, GSList *files);
/* These ask first. The arrays are of TfFile. */
void    files_export(TfVault *tv, const GPtrArray *files);
void    files_delete(TfVault *tv, const GPtrArray *files);
char  **files_paths(const GPtrArray *files);

/* ======================================================================== */
/* text.c - texts                                                            */
/* ======================================================================== */

typedef struct {
    Vault      *vault;              /* a reference */
    char       *path;
    /* From here on, once it is loaded: */
    const char *encoding;           /* its name */
    bool        crlf;               /* Windows line ends */
    bool        read_only;
    bool        cut_up;             /* and very long lines are broken up */
    struct TextPrivate *priv;
} TextFile;

TextFile *text_file_new(Vault *v, const char *path);
void      text_file_free(TextFile *t);  /* what is still on its way is not reported any more */
/* text is NULL if there is a problem. */
typedef void (*TextLoaded)(const char *text, const char *problem, gpointer data);
void      text_file_load(TextFile *t, TextLoaded func, gpointer data);
/* changed: somebody else has written to the file since, so it was left alone. To overwrite
 * it anyway, save it with force. problem is NULL if all went well. */
typedef void (*TextSaved)(bool changed, const char *problem, gpointer data);
void      text_file_save(TextFile *t, const char *text, bool force, TextSaved func,
                         gpointer data);
/* Stores the text next to the file, at once. The name it got, for showing, or NULL. */
char     *text_file_rescue(TextFile *t, const char *text);

/* ======================================================================== */
/* convert.c - JPEG files as JPEG XL, which takes less space, and back       */
/* ======================================================================== */

/* What the item in the menu of these files says, or NULL if there is nothing to convert.
 * back: from JPEG XL to JPEG, which is only for those that were made from a JPEG file. */
const char *files_can_convert(TfVault *tv, const GPtrArray *files, bool back);
/* Asks first. Nothing gets lost, or it is not done. */
void        files_convert(TfVault *tv, const GPtrArray *files, bool back);

/* ======================================================================== */
/* turn.c - keeping a picture turned, without any loss                       */
/* ======================================================================== */

/* For use in threads. quarters: turns by 90 degrees to the right, 1 to 3 */
bool picture_can_turn(GBytes *file);
bool picture_save_turned(Vault *v, const char *path, int quarters, GError **error);

G_END_DECLS

#endif
