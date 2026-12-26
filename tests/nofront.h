/* TuxFS - see nofront.c.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_NOFRONT_H
#define TUXFS_NOFRONT_H

#include "app/front.h"

extern int nofront_said, nofront_hidden;
extern bool nofront_later;
extern void (*nofront_end)(void);       /* what front_end() does, or NULL */

#endif
