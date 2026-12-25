/* TuxFS - Reed-Solomon arithmetic for repair data.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * k data blocks get m further ones, k + m <= 256. Any m of all of them may be
 * lost. Row r of the further ones is the sum over all columns c of
 * rs_coef(r, c) * data[c], a Cauchy matrix over GF(2^8). */
#ifndef TUXFS_RS_H
#define TUXFS_RS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void    rs_init(void);          /* once, before anything else */
uint8_t rs_coef(int row, int col);
/* out += c * in */
void    rs_add(uint8_t *out, const uint8_t *in, uint8_t c, size_t n);
/* The inverse of the n x n matrix coef(rows[i], cols[j]), row by row. */
void    rs_invert(const int *rows, const int *cols, int n, uint8_t *inverse);

/* XXH64: finds accidental changes, and fast. No protection against malice,
 * which is up to the encryption. */
uint64_t block_sum(const void *data, size_t n);

#endif
