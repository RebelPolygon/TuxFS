/* TuxFS - Twofish, Serpent, CAST-256 and MARS, for CryFS volumes that use them.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * CryFS lets people pick these and OpenSSL has none of them. Ported from the
 * public-domain sources in Crypto++. GCM and CFB only ever run a block cipher
 * forwards, so there is no decryption here. */
#include <string.h>

#include "blockcipher_tables.h"
#include "crypto.h"

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
#define ROLV(x, n) (((x) << ((n) & 31)) | ((x) >> (-(n) & 31)))
#define B(x, n) ((uint8_t)((x) >> (8 * (n))))

static inline uint32_t get_le(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return GUINT32_FROM_LE(v);
}

static inline void put_le(uint8_t *p, uint32_t v)
{
    v = GUINT32_TO_LE(v);
    memcpy(p, &v, 4);
}

static inline uint32_t get_be(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return GUINT32_FROM_BE(v);
}

static inline void put_be(uint8_t *p, uint32_t v)
{
    v = GUINT32_TO_BE(v);
    memcpy(p, &v, 4);
}

/* ---- Twofish ------------------------------------------------------------- */

typedef struct {
    uint32_t k[40], s[4][256];
} Twofish;

static uint32_t twofish_mds[4][256];

static uint8_t gf_mul(uint8_t a, uint8_t b, unsigned poly)
{
    unsigned r = 0, x = a;
    for (; b; b >>= 1, x <<= 1) {
        if (x & 0x100)
            x ^= poly;
        if (b & 1)
            r ^= x;
    }
    return (uint8_t)r;
}

static void twofish_init_mds(void)
{
    static const uint8_t m[4][4] = {{0x01, 0x5b, 0xef, 0xef},
                                    {0xef, 0xef, 0x5b, 0x01},
                                    {0x5b, 0xef, 0x01, 0xef},
                                    {0x5b, 0x01, 0xef, 0x5b}};
    static gsize once;
    if (!g_once_init_enter(&once))
        return;
    for (int c = 0; c < 4; c++)
        for (int i = 0; i < 256; i++) {
            uint8_t v = twofish_q[(c & 1 ? 0 : 256) + i];
            uint32_t w = 0;
            for (int r = 0; r < 4; r++)
                w |= (uint32_t)gf_mul(v, m[c][r], 0x169) << (8 * r);
            twofish_mds[c][i] = w;
        }
    g_once_init_leave(&once, 1);
}

static uint32_t twofish_rs(uint32_t hi, uint32_t lo)
{
    for (int i = 0; i < 8; i++) {
        uint32_t c = hi >> 24;
        uint32_t c2 = (c << 1) ^ (c & 0x80 ? 0x14d : 0);
        uint32_t c1 = c2 ^ (c >> 1) ^ (c & 1 ? 0x14d >> 1 : 0);
        hi = (c | c1 << 8 | c2 << 16 | c1 << 24) ^ (hi << 8) ^ (lo >> 24);
        lo <<= 8;
    }
    return hi;
}

static uint32_t twofish_h0(uint32_t x, const uint32_t *key, size_t len)
{
#define Q(a, b, c, d)                                                          \
    ((uint32_t)twofish_q[256 * a + B(x, 0)] |                                  \
     (uint32_t)twofish_q[256 * b + B(x, 1)] << 8 |                             \
     (uint32_t)twofish_q[256 * c + B(x, 2)] << 16 |                            \
     (uint32_t)twofish_q[256 * d + B(x, 3)] << 24)
    x |= x << 8 | x << 16 | x << 24;
    if (len == 4) {
        x = Q(1, 0, 0, 1) ^ key[6];
        x = Q(1, 1, 0, 0) ^ key[4];
    }
    x = Q(0, 1, 0, 1) ^ key[2];
    return Q(0, 0, 1, 1) ^ key[0];
#undef Q
}

static uint32_t twofish_h(uint32_t x, const uint32_t *key, size_t len)
{
    x = twofish_h0(x, key, len);
    return twofish_mds[0][B(x, 0)] ^ twofish_mds[1][B(x, 1)] ^
           twofish_mds[2][B(x, 2)] ^ twofish_mds[3][B(x, 3)];
}

static void twofish_setkey(void *ctx, const uint8_t *user, size_t n)
{
    Twofish *t = ctx;
    uint32_t key[8], sv[8] = {0};
    size_t len = n / 8;
    twofish_init_mds();
    for (size_t i = 0; i < 2 * len; i++)
        key[i] = get_le(user + 4 * i);
    for (uint32_t i = 0; i < 40; i += 2) {
        uint32_t a = twofish_h(i, key, len);
        uint32_t b = ROL(twofish_h(i + 1, key + 1, len), 8);
        t->k[i] = a + b;
        t->k[i + 1] = ROL(a + 2 * b, 9);
    }
    for (size_t i = 0; i < len; i++)
        sv[2 * (len - i - 1)] = twofish_rs(key[2 * i + 1], key[2 * i]);
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t x = twofish_h0(i, sv, len);
        for (int c = 0; c < 4; c++)
            t->s[c][i] = twofish_mds[c][B(x, c)];
    }
    wipe(key, sizeof key);
    wipe(sv, sizeof sv);
}

static void twofish_encrypt(const void *ctx, const uint8_t in[16],
                            uint8_t out[16])
{
    const Twofish *t = ctx;
    uint32_t a = get_le(in) ^ t->k[0], b = get_le(in + 4) ^ t->k[1];
    uint32_t c = get_le(in + 8) ^ t->k[2], d = get_le(in + 12) ^ t->k[3];
    for (int r = 0; r < 16; r++) {
        uint32_t x = t->s[0][B(a, 0)] ^ t->s[1][B(a, 1)] ^ t->s[2][B(a, 2)] ^
                     t->s[3][B(a, 3)];
        uint32_t y = t->s[0][B(b, 3)] ^ t->s[1][B(b, 0)] ^ t->s[2][B(b, 1)] ^
                     t->s[3][B(b, 2)];
        x += y;
        y += x + t->k[9 + 2 * r];
        x += t->k[8 + 2 * r];
        c = ROR(c ^ x, 1);
        d = ROL(d, 1) ^ y;
        x = a; a = c; c = x;
        y = b; b = d; d = y;
    }
    put_le(out, c ^ t->k[4]);
    put_le(out + 4, d ^ t->k[5]);
    put_le(out + 8, a ^ t->k[6]);
    put_le(out + 12, b ^ t->k[7]);
}

const BlockCipher bc_twofish = {sizeof(Twofish), twofish_setkey,
                                twofish_encrypt};

/* ---- Serpent --------------------------------------------------------------- */

/* The S-box macros leave their result in shuffled registers. */
#define SERPENT_BOX(n, o0, o1, o2, o3)                                         \
    static inline void serpent_s##n(uint32_t x[4])                             \
    {                                                                          \
        uint32_t r0 = x[0], r1 = x[1], r2 = x[2], r3 = x[3], r4;               \
        SBOX##n(r0, r1, r2, r3, r4)                                            \
        x[0] = o0;                                                             \
        x[1] = o1;                                                             \
        x[2] = o2;                                                             \
        x[3] = o3;                                                             \
    }
SERPENT_BOX(0, r1, r4, r2, r0)
SERPENT_BOX(1, r2, r0, r3, r1)
SERPENT_BOX(2, r2, r3, r1, r4)
SERPENT_BOX(3, r1, r2, r3, r4)
SERPENT_BOX(4, r1, r4, r0, r3)
SERPENT_BOX(5, r1, r3, r0, r2)
SERPENT_BOX(6, r0, r1, r4, r2)
SERPENT_BOX(7, r2, r4, r3, r0)

static inline void serpent_box(int n, uint32_t x[4])
{
    switch (n & 7) {
    case 0: serpent_s0(x); break;
    case 1: serpent_s1(x); break;
    case 2: serpent_s2(x); break;
    case 3: serpent_s3(x); break;
    case 4: serpent_s4(x); break;
    case 5: serpent_s5(x); break;
    case 6: serpent_s6(x); break;
    default: serpent_s7(x); break;
    }
}

static void serpent_setkey(void *ctx, const uint8_t *user, size_t n)
{
    uint32_t *k = ctx, w[140] = {0};
    for (size_t i = 0; i < n / 4; i++)
        w[i] = get_le(user + 4 * i);
    if (n < 32)
        w[n / 4] = 1;
    for (uint32_t i = 8; i < 140; i++)
        w[i] = ROL(w[i - 8] ^ w[i - 5] ^ w[i - 3] ^ w[i - 1] ^ 0x9e3779b9 ^
                   (i - 8), 11);
    memcpy(k, w + 8, 132 * 4);
    for (int i = 0; i < 33; i++)
        serpent_box(35 - i, k + 4 * i);
    wipe(w, sizeof w);
}

static void serpent_encrypt(const void *ctx, const uint8_t in[16],
                            uint8_t out[16])
{
    const uint32_t *k = ctx;
    uint32_t x[4];
    for (int i = 0; i < 4; i++)
        x[i] = get_le(in + 4 * i);
    for (int r = 0;; r++) {
        for (int i = 0; i < 4; i++)
            x[i] ^= k[4 * r + i];
        if (r == 32)
            break;
        serpent_box(r, x);
        if (r == 31)
            continue;
        x[0] = ROL(x[0], 13);
        x[2] = ROL(x[2], 3);
        x[3] = ROL(x[3] ^ x[2] ^ (x[0] << 3), 7);
        x[1] = ROL(x[1] ^ x[0] ^ x[2], 1);
        x[0] = ROL(x[0] ^ x[1] ^ x[3], 5);
        x[2] = ROL(x[2] ^ x[3] ^ (x[1] << 7), 22);
    }
    for (int i = 0; i < 4; i++)
        put_le(out + 4 * i, x[i]);
}

const BlockCipher bc_serpent = {132 * 4, serpent_setkey, serpent_encrypt};

/* ---- CAST-256 --------------------------------------------------------------- */

static inline uint32_t cast_f(int type, uint32_t d, uint32_t km, uint32_t kr)
{
    uint32_t t = type == 1 ? km + d : type == 2 ? km ^ d : km - d;
    t = ROLV(t, kr);
    uint32_t a = cast_s[B(t, 3)], b = cast_s[256 + B(t, 2)];
    uint32_t c = cast_s[512 + B(t, 1)], e = cast_s[768 + B(t, 0)];
    return type == 1   ? ((a ^ b) - c) + e
           : type == 2 ? ((a - b) + c) ^ e
                       : ((a + b) ^ c) - e;
}

typedef struct {
    uint32_t km[12][4], kr[12][4];
} Cast;

static void cast_setkey(void *ctx, const uint8_t *user, size_t n)
{
    static const uint8_t type[8] = {1, 2, 3, 1, 2, 3, 1, 2};
    Cast *c = ctx;
    uint32_t k[8] = {0}, m = 0x5a827999, r = 19;
    for (size_t i = 0; i < n / 4; i++)
        k[i] = get_be(user + 4 * i);
    for (int i = 0; i < 24; i++) {
        for (int j = 0; j < 8; j++) {
            k[(6 - j) & 7] ^= cast_f(type[j], k[(7 - j) & 7], m, r);
            m += 0x6ed9eba1;
            r = (r + 17) & 31;
        }
        if (i & 1)
            for (int j = 0; j < 4; j++) {
                c->kr[i / 2][j] = k[2 * j] & 31;
                c->km[i / 2][j] = k[7 - 2 * j];
            }
    }
    wipe(k, sizeof k);
}

static void cast_encrypt(const void *ctx, const uint8_t in[16],
                         uint8_t out[16])
{
    const Cast *c = ctx;
    uint32_t x[4];
    for (int i = 0; i < 4; i++)
        x[i] = get_be(in + 4 * i);
    for (int q = 0; q < 12; q++) {
        const uint32_t *m = c->km[q], *r = c->kr[q];
        if (q < 6) {
            x[2] ^= cast_f(1, x[3], m[0], r[0]);
            x[1] ^= cast_f(2, x[2], m[1], r[1]);
            x[0] ^= cast_f(3, x[1], m[2], r[2]);
            x[3] ^= cast_f(1, x[0], m[3], r[3]);
        } else {
            x[3] ^= cast_f(1, x[0], m[3], r[3]);
            x[0] ^= cast_f(3, x[1], m[2], r[2]);
            x[1] ^= cast_f(2, x[2], m[1], r[1]);
            x[2] ^= cast_f(1, x[3], m[0], r[0]);
        }
    }
    for (int i = 0; i < 4; i++)
        put_be(out + 4 * i, x[i]);
}

const BlockCipher bc_cast256 = {sizeof(Cast), cast_setkey, cast_encrypt};

/* ---- MARS -------------------------------------------------------------------- */

static void mars_setkey(void *ctx, const uint8_t *user, size_t n)
{
    uint32_t *k = ctx, t[15] = {0};
    for (size_t i = 0; i < n / 4; i++)
        t[i] = get_le(user + 4 * i);
    t[n / 4] = (uint32_t)(n / 4);
    for (uint32_t j = 0; j < 4; j++) {
        for (uint32_t i = 0; i < 15; i++)
            t[i] ^= ROL(t[(i + 8) % 15] ^ t[(i + 13) % 15], 3) ^ (4 * i + j);
        for (int round = 0; round < 4; round++)
            for (int i = 0; i < 15; i++)
                t[i] = ROL(t[i] + mars_s[t[(i + 14) % 15] % 512], 9);
        for (int i = 0; i < 10; i++)
            k[10 * j + (uint32_t)i] = t[4 * i % 15];
    }
    for (int i = 5; i < 37; i += 2) {   /* fix weak multiplication keys */
        uint32_t w = k[i] | 3;
        uint32_t m = (~w ^ (w << 1)) & (~w ^ (w >> 1)) & 0x7ffffffe;
        m &= m >> 1; m &= m >> 2; m &= m >> 4;
        m |= m << 1; m |= m << 2; m |= m << 4;
        m &= 0x7ffffffc;
        k[i] = w ^ (ROLV(mars_s[265 + (k[i] & 3)], k[i - 1]) & m);
    }
    wipe(t, sizeof t);
}

static void mars_encrypt(const void *ctx, const uint8_t in[16],
                         uint8_t out[16])
{
#define S0(x) mars_s[(x) & 0xff]
#define S1(x) mars_s[256 + ((x) & 0xff)]
    const uint32_t *k = ctx;
    uint32_t a = get_le(in) + k[0], b = get_le(in + 4) + k[1];
    uint32_t c = get_le(in + 8) + k[2], d = get_le(in + 12) + k[3], t;
    for (int i = 0; i < 8; i++) {
        b = (b ^ S0(a)) + S1(a >> 8);
        c += S0(a >> 16);
        a = ROR(a, 24);
        d ^= S1(a);
        a += i % 4 == 0 ? d : i % 4 == 1 ? b : 0;
        t = a; a = b; b = c; c = d; d = t;
    }
    for (int i = 0; i < 16; i++) {
        t = ROL(a, 13);
        uint32_t r = ROL(t * k[2 * i + 5], 10);
        uint32_t m = a + k[2 * i + 4];
        uint32_t l = mars_s[m & 0x1ff] ^ ROR(r, 5) ^ r;
        l = ROLV(l, r);
        c += ROLV(m, ROR(r, 5));
        if (i < 8) {
            b += l;
            d ^= r;
        } else {
            d += l;
            b ^= r;
        }
        a = b; b = c; c = d; d = t;
    }
    for (int i = 0; i < 8; i++) {
        a -= i % 4 == 2 ? d : i % 4 == 3 ? b : 0;
        b ^= S1(a);
        c -= S0(a >> 24);
        t = ROL(a, 24);
        d = (d - S1(a >> 16)) ^ S0(t);
        a = b; b = c; c = d; d = t;
    }
    put_le(out, a - k[36]);
    put_le(out + 4, b - k[37]);
    put_le(out + 8, c - k[38]);
    put_le(out + 12, d - k[39]);
#undef S0
#undef S1
}

const BlockCipher bc_mars = {40 * 4, mars_setkey, mars_encrypt};
