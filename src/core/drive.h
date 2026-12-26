/* TuxFS - getting files onto the drive while they are being written.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The system keeps in memory what is written, and gigabytes fit in there. A slow drive, like
 * most USB sticks, would seem to be done within seconds, and then the end would take minutes
 * without any progress. */
#ifndef TUXFS_DRIVE_H
#define TUXFS_DRIVE_H

#include <glib.h>

typedef struct Drive Drive;

/* path: a file or folder on the drive. NULL if that cannot be opened, which is fine for the
 * other functions: they do nothing then. */
Drive *drive_open(const char *path);
/* So much more was written. Waits for the drive if it is about a second behind. */
void   drive_wrote(Drive *d, guint64 bytes);
/* Waits for all the rest. Returns 0, or the first error since drive_open() as -errno. */
int    drive_finish(Drive *d);
void   drive_close(Drive *d);

#endif
