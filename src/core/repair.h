/* TuxFS - repair data: brings back damaged parts of a vault.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Works on the encrypted files, whatever their format, and without a key. For a
 * vault in /x/Name, it is kept in /x/Name.repair, so that no other program that
 * uses the vault ever comes across it. */
#ifndef TUXFS_REPAIR_H
#define TUXFS_REPAIR_H

#include <gio/gio.h>
#include <stdbool.h>

/* How long work tells how far it is. Called from its thread; may be NULL. */
typedef struct {
    void   (*total)(gpointer data, guint64 bytes);   /* more than once */
    bool   (*advance)(gpointer data, guint64 bytes); /* false: stop */
    gpointer data;
} Progress;

typedef enum {
    REPAIR_LOOK       = 0,          /* only look */
    REPAIR_FIX        = 1 << 0,     /* repair what is damaged */
    REPAIR_BRING_BACK = 1 << 1,     /* and files that are gone */
    REPAIR_DOUBTFUL   = 1 << 2,     /* and those of which nobody knows */
} RepairMode;

typedef struct {
    guint files;                    /* that are protected */
    guint damaged, missing;         /* found to be */
    guint doubtful;                 /* not what they were, though their time is: they
                                     * may have been changed on purpose */
    guint fixed;                    /* of these */
    guint hopeless;                 /* damaged or missing, and beyond repair */
    guint changed, added;           /* since: cannot be checked */
    guint bad_volumes;              /* damage in the repair data itself */
    GPtrArray *names;               /* "path: what", relative to the vault */
    /* Only of a single file: */
    guint64 payload;                /* what is protected, from its start */
    int     percent;
    bool    renewed;                /* see repair_renew() */
} RepairReport;
void repair_report_free(RepairReport *r);

/* "/x/Name.repair" */
char *repair_folder(const char *vault_dir);
/* false: there is none. Each result may be NULL. */
bool  repair_info(const char *vault_dir, guint64 *size, int *percent, gint64 *made);
/* Creates it, or brings it up to date reading only what changed. The vault must
 * not be written to meanwhile. */
bool  repair_update(const char *vault_dir, int percent, const Progress *p,
                    GError **error);
bool  repair_remove(const char *vault_dir, GError **error);
RepairReport *repair_run(const char *vault_dir, RepairMode mode, const Progress *p,
                         GError **error);

/* The same for a single file, which carries its repair data at its end. fd has
 * to be readable and writable. */
bool    repair_append(int fd, int percent, const Progress *p, GError **error);
/* Length of what was there before, which is all of it without repair data. */
guint64 repair_payload(int fd);
/* 0: it has none. */
int     repair_percent_of(int fd);
/* Finds the repair data even if the end of the file is missing. */
RepairReport *repair_run_file(int fd, RepairMode mode, const Progress *p,
                              GError **error);
/* Makes the repair data anew if it was damaged and all the rest is in order. */
void    repair_renew(int fd, RepairReport *r, const Progress *p);

#endif
