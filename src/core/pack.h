/* TuxFS - a whole vault in one file.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Such a file is a plain tar archive of the encrypted folder: nothing is
 * decrypted on the way, and "tar xf" gets the vault out again without TuxFS.
 * Repair data, if wanted, follows after the end of the archive, where tar does
 * not look. */
#ifndef TUXFS_PACK_H
#define TUXFS_PACK_H

#include "repair.h"
#include "vault.h"

#define PACK_SUFFIX ".tuxvault"

/* VAULT_UNKNOWN if the file is something else. */
VaultType pack_detect(const char *file);
/* Per cent of repair data in the file, 0 = none. */
int       pack_repair_percent(const char *file);
/* false: something else than zeros or repair data follows the archive, or it is not
 * complete. That is what remains of repair data if a file was cut off. */
bool pack_ends_well(const char *file);

/* What a file was like, to notice when somebody else writes to it. */
typedef struct {
    gint64 size, sec, nsec;
} PackStamp;
/* false: there is no such file */
bool pack_stamp(const char *file, PackStamp *stamp);

/* Replaces file, if there is one, once the new one is complete. name is the
 * folder that unpacking creates. The vault must not be written to meanwhile.
 * Unless the file still is as expected (may be NULL), it is left alone, and the
 * new one is put next to it under another name; *stored (may be NULL) is the path
 * it got. If file is a link, what it leads to is replaced. */
bool pack_create(const char *dir, const char *file, const char *name,
                 int repair_percent, const PackStamp *expected, char **stored,
                 const Progress *p, GError **error);

typedef struct {
    RepairReport *repair;           /* if its repair data was of use, or NULL */
    bool          damaged;          /* still: some of the vault may be missing */
    PackStamp     stamp;            /* of what was unpacked */
} PackFound;
void pack_found_clear(PackFound *f);
/* dir is created and must not exist. If the file has repair data, it is checked
 * and, where necessary, repaired first. */
bool pack_extract(const char *file, const char *dir, const Progress *p,
                  PackFound *found, GError **error);
/* Only what it takes to check a password. */
bool pack_extract_config(const char *file, const char *dir, GError **error);
/* Adds, changes or (with 0) removes the repair data. */
bool pack_set_repair(const char *file, int percent, const Progress *p, GError **error);
/* Whatever the modes in it say. */
void pack_remove_tree(const char *path);

#endif
