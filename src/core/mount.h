/* TuxFS - shows an open vault as a folder to every program of this user.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Speaks the kernel's FUSE protocol itself. The only outside help needed is the
 * fusermount3 (or fusermount) program every distribution ships, as only root
 * may mount. */
#ifndef TUXFS_MOUNT_H
#define TUXFS_MOUNT_H

#include "vault.h"

typedef struct Mount Mount;

/* Called from another thread once the folder is gone although nobody asked us:
 * somebody ejected it in the file manager. */
typedef void (*MountLostFunc)(Mount *m, gpointer data);

/* NULL if mounting should work, otherwise what is missing. */
const char *mount_unavailable(void);

/* Creates the folder if necessary. label names the volume in df and the like. */
Mount *mount_new(Vault *v, const char *folder, const char *label,
                 MountLostFunc lost, gpointer data, GError **error);
/* The same for some files in one folder of the vault only. Of what else is there, programs
 * neither learn the names, nor can they write over it. What they add themselves can be seen,
 * and is in the vault. */
Mount *mount_files(Vault *v, const char *dir, char *const *names, const char *folder,
                   const char *label, MountLostFunc lost, gpointer data, GError **error);
/* For such a one. DONE: all programs that had a file open there have ended. If one opens it
 * whose end cannot be noticed, it stays IN_USE. */
typedef enum { MOUNT_UNUSED, MOUNT_IN_USE, MOUNT_DONE } MountUse;
MountUse mount_use(Mount *m);
/* Whether something is mounted there already, by whomever. Not if it is only left from a
 * crash. */
bool   mount_in_way(const char *folder);
/* Detaches what is only left from a crash of TuxFS, and removes those folders in base. */
void   mount_clean_up(const char *base);
const char *mount_folder(const Mount *m);
/* Where a path in it leads to in the vault, or NULL if it is not in there, or not all of it
 * can be seen there. */
char       *mount_inner(const Mount *m, const char *path);
gint64      mount_since(const Mount *m);        /* seconds since 1970 */
bool        mount_is_gone(Mount *m);    /* detached by somebody else */

/* Fails with G_IO_ERROR_BUSY while programs use the folder, unless forced. On
 * success m is freed, and so is the folder if mount_new() created it. */
bool mount_free(Mount *m, bool force, GError **error);

/* Names of the programs that have something in the folder open. For single files, also of
 * those that had them open and are still running, as far as they can be told. */
char **mount_users(Mount *m);

#endif
