/* TuxFS - tests of the arithmetic behind repair data.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <glib.h>
#include <stdio.h>
#include <string.h>

#include "core/rs.h"

static int bad;
static void check(const char *what, bool ok)
{
    printf("%-52s %s\n", what, ok ? "ok" : "FAILED");
    bad |= !ok;
}

/* Bit by bit, independent of the tables. */
static uint8_t slow_mul(uint8_t a, uint8_t b)
{
    int r = 0, x = a;
    for (; b; b >>= 1) {
        if (b & 1)
            r ^= x;
        x = x << 1 ^ (x & 128 ? 0x11d : 0);
    }
    return (uint8_t)r;
}

/* Loses as many blocks as possible and gets them back. */
static bool round_trip(int k, int m, int lost, size_t len)
{
    uint8_t *data = g_malloc((size_t)(k + 1) * len), *par = g_malloc0((size_t)m * len + 1);
    uint8_t *inverse = g_malloc((size_t)(lost * lost) + 1), *out = g_malloc0((size_t)lost * len + 1);
    int *cols = g_new(int, k), *rows = g_new(int, m);
    bool ok = true;
    for (size_t i = 0; i < (size_t)k * len; i++)
        data[i] = (uint8_t)g_random_int();
    for (int r = 0; r < m; r++)
        for (int c = 0; c < k; c++)
            rs_add(par + (size_t)r * len, data + (size_t)c * len, rs_coef(r, c), len);
    for (int i = 0; i < k; i++)
        cols[i] = i;
    for (int i = 0; i < m; i++)
        rows[i] = i;
    for (int i = 0; i < lost; i++) {        /* random choices to the front */
        int a = g_random_int_range(i, k), t = cols[i];
        cols[i] = cols[a];
        cols[a] = t;
        a = g_random_int_range(i, m);
        t = rows[i];
        rows[i] = rows[a];
        rows[a] = t;
    }
    rs_invert(rows, cols, lost, inverse);
    for (int i = 0; i < lost; i++) {
        for (int c = lost; c < k; c++)      /* take out what is still there */
            rs_add(par + (size_t)rows[i] * len, data + (size_t)cols[c] * len,
                   rs_coef(rows[i], cols[c]), len);
    }
    for (int i = 0; i < lost; i++) {
        for (int j = 0; j < lost; j++)
            rs_add(out + (size_t)i * len, par + (size_t)rows[j] * len, inverse[i * lost + j], len);
        ok &= !memcmp(out + (size_t)i * len, data + (size_t)cols[i] * len, len);
    }
    g_free(data); g_free(par); g_free(inverse); g_free(out); g_free(cols); g_free(rows);
    return ok;
}

int main(void)
{
    bool ok = true;
    uint8_t in[256], out[256], want[256];
    rs_init();
    for (int i = 0; i < 256; i++)
        in[i] = (uint8_t)i;
    for (int c = 0; c < 256; c++)
        for (int n = 0; n <= 256; n += c % 7 + 1) {
            for (int i = 0; i < 256; i++) {
                out[i] = (uint8_t)(i * 31 + c);
                want[i] = out[i] ^ (i < n ? slow_mul((uint8_t)c, in[i]) : 0);
            }
            rs_add(out, in, (uint8_t)c, (size_t)n);
            ok &= !memcmp(out, want, 256);
        }
    check("products, all factors and lengths", ok);
    ok = true;
    for (int r = 0; r < 128; r++)
        for (int c = 0; c < 128; c++)
            ok &= slow_mul(rs_coef(r, c), (uint8_t)((255 - r) ^ c)) == 1;
    check("coefficients", ok);
    ok = true;
    for (int i = 0; i < 400; i++) {
        int k = g_random_int_range(1, 254), m = g_random_int_range(1, 256 - k);
        ok &= round_trip(k, m, g_random_int_range(0, MIN(k, m) + 1), (size_t)g_random_int_range(1, 90));
    }
    ok &= round_trip(230, 25, 25, 4096) && round_trip(1, 2, 1, 4096) && round_trip(128, 127, 127, 64);
    check("lost blocks come back", ok);
    check("XXH64", block_sum("", 0) == 0xEF46DB3751D8E999ull && block_sum("a", 1) == 0xD24EC4F1A98C6E5Bull &&
          block_sum("abc", 3) == 0x44BC2CF5AD770999ull &&
          block_sum("Nobody inspects the spammish repetition", 39) == 0xFBCEA83C8A378BF1ull);
    /* Speed, for information */
    static uint8_t block[4096], sum[4096];
    gint64 t = g_get_monotonic_time();
    for (int i = 0; i < 200000; i++)
        rs_add(sum, block, (uint8_t)(i | 2), sizeof block);
    double a = 200000 * 4096.0 / (double)(g_get_monotonic_time() - t) / 1000;
    t = g_get_monotonic_time();
    uint64_t h = 0;
    for (int i = 0; i < 200000; i++)
        h += block_sum(block, sizeof block);
    printf("rs_add %.1f GB/s, block_sum %.1f GB/s%s\n", a,
           200000 * 4096.0 / (double)(g_get_monotonic_time() - t) / 1000, h ? "" : " ");
    return bad;
}
