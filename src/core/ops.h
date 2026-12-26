/* TuxFS - long-running work on files, in a thread of its own.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Counterpart of DroidFS's FileOperationService. A side is either a vault or,
 * when NULL, the computer's own files. Of these, only OP_WIPE ever deletes any. */
#ifndef TUXFS_OPS_H
#define TUXFS_OPS_H

#include "repair.h"
#include "vault.h"

typedef enum {
    OP_COPY,        /* also import (from == NULL) and export (to == NULL) */
    OP_MOVE,
    OP_DELETE,
    OP_WIPE,        /* overwrite and delete what was imported, op_start_wipe() */
    OP_CHECK,       /* read and verify everything below the sources */
    OP_OTHER,       /* op_run() */
} OpKind;

typedef enum {
    OP_ANSWER_SKIP,
    OP_ANSWER_REPLACE,      /* for two folders: merge */
    OP_ANSWER_KEEP_BOTH,
    OP_ANSWER_CANCEL,
} OpAnswer;

typedef struct {
    const char *name;       /* what already exists */
    bool        folders;    /* both are folders, so replacing means merging */
    bool        can_replace;/* false for a folder in place of a file */
    const struct stat *there, *coming;
} OpConflict;

typedef struct Op Op;

/* All three are called in the operation's thread. ask blocks it. */
typedef struct {
    OpAnswer (*ask)(Op *op, const OpConflict *c, bool *for_all, gpointer data);
    void     (*finished)(Op *op, gpointer data);
    gpointer data;
} OpCallbacks;

typedef struct {
    guint64 bytes_done, bytes_total;
    guint   items_done, items_total;
    bool    counting;       /* totals are not final yet */
    char   *current;        /* free with g_free() */
} OpProgress;

/* The lists, which end with NULL, and dest_dir are copied. dest_dir only matters for
 * copy and move. avoid, which may be NULL: files and folders of the computer that
 * belong to open vaults. Nothing is taken from there and nothing is put there. */
Op  *op_start(OpKind kind, Vault *from, char *const *paths, Vault *to,
              const char *dest_dir, char *const *avoid, const OpCallbacks *cb);
/* What an import took from the computer, once it has finished. Later calls and other
 * operations return NULL. */
GPtrArray *op_take_originals(Op *op);
/* Overwrites and deletes these, except for what has changed since. Takes the list. */
Op  *op_start_wipe(GPtrArray *originals, const OpCallbacks *cb);
/* Paths of what was wiped, for forgetting them elsewhere too. After finished. */
char **op_wiped(const Op *op);
/* Runs something else with progress and a way to stop it. target: a file or folder on the
 * drive that it writes to, NULL if that is not much. */
Op  *op_run(void (*work)(const Progress *p, gpointer data), gpointer data,
            const char *target, const OpCallbacks *cb);
void op_cancel(Op *op);
void op_progress(Op *op, OpProgress *out);

/* After finished was called. */
OpKind      op_kind(const Op *op);
/* Not if op_cancel() came too late to change anything. */
bool        op_cancelled(const Op *op);
/* Messages like "photos/a.jpg: No space left on device" */
GPtrArray  *op_errors(const Op *op);
guint       op_items_done(const Op *op);
/* Where the first source ended up, NULL if nowhere. */
const char *op_first_result(const Op *op);
/* Waits for the thread to end. */
void        op_free(Op *op);

/* "photo.jpg" -> "photo (2).jpg" */
char       *op_numbered_name(const char *name, bool folder, int n);

#endif
