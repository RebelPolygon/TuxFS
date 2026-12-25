/* TuxFS - Reed-Solomon arithmetic for repair data.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "rs.h"

#include <glib.h>
#include <string.h>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define HAVE_X86 1
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif

#define POLYNOMIAL 0x11d

static uint8_t exp_table[512], log_table[256];
/* Products with each low and each high half of a byte. */
static uint8_t halves[256][2][16];

static uint8_t mul(uint8_t a, uint8_t b)
{
    return a && b ? exp_table[log_table[a] + log_table[b]] : 0;
}

static uint8_t inv(uint8_t a)
{
    return exp_table[255 - log_table[a]];
}

typedef void (*AddFunc)(uint8_t *out, const uint8_t *in, uint8_t c, size_t n);

static void add_plain(uint8_t *out, const uint8_t *in, uint8_t c, size_t n)
{
    const uint8_t *lo = halves[c][0], *hi = halves[c][1];
    for (size_t i = 0; i < n; i++)
        out[i] ^= lo[in[i] & 15] ^ hi[in[i] >> 4];
}

#ifdef HAVE_X86
__attribute__((target("ssse3")))
static void add_ssse3(uint8_t *out, const uint8_t *in, uint8_t c, size_t n)
{
    const __m128i lo = _mm_loadu_si128((const __m128i *)halves[c][0]);
    const __m128i hi = _mm_loadu_si128((const __m128i *)halves[c][1]);
    const __m128i low = _mm_set1_epi8(15);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)(in + i));
        __m128i y = _mm_loadu_si128((const __m128i *)(out + i));
        __m128i a = _mm_shuffle_epi8(lo, _mm_and_si128(x, low));
        __m128i b = _mm_shuffle_epi8(hi, _mm_and_si128(_mm_srli_epi64(x, 4), low));
        y = _mm_xor_si128(y, _mm_xor_si128(a, b));
        _mm_storeu_si128((__m128i *)(out + i), y);
    }
    add_plain(out + i, in + i, c, n - i);
}

__attribute__((target("avx2")))
static void add_avx2(uint8_t *out, const uint8_t *in, uint8_t c, size_t n)
{
    const __m256i lo = _mm256_broadcastsi128_si256(
        _mm_loadu_si128((const __m128i *)halves[c][0]));
    const __m256i hi = _mm256_broadcastsi128_si256(
        _mm_loadu_si128((const __m128i *)halves[c][1]));
    const __m256i low = _mm256_set1_epi8(15);
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(in + i));
        __m256i y = _mm256_loadu_si256((const __m256i *)(out + i));
        __m256i a = _mm256_shuffle_epi8(lo, _mm256_and_si256(x, low));
        __m256i b = _mm256_shuffle_epi8(
            hi, _mm256_and_si256(_mm256_srli_epi64(x, 4), low));
        y = _mm256_xor_si256(y, _mm256_xor_si256(a, b));
        _mm256_storeu_si256((__m256i *)(out + i), y);
    }
    add_plain(out + i, in + i, c, n - i);
}
#endif

#ifdef __aarch64__
static void add_neon(uint8_t *out, const uint8_t *in, uint8_t c, size_t n)
{
    const uint8x16_t lo = vld1q_u8(halves[c][0]), hi = vld1q_u8(halves[c][1]);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        uint8x16_t x = vld1q_u8(in + i), y = vld1q_u8(out + i);
        uint8x16_t a = vqtbl1q_u8(lo, vandq_u8(x, vdupq_n_u8(15)));
        uint8x16_t b = vqtbl1q_u8(hi, vshrq_n_u8(x, 4));
        vst1q_u8(out + i, veorq_u8(y, veorq_u8(a, b)));
    }
    add_plain(out + i, in + i, c, n - i);
}
#endif

static AddFunc add = add_plain;

static gpointer make_tables(gpointer unused)
{
    int x = 1;
    for (int i = 0; i < 255; i++) {
        exp_table[i] = exp_table[i + 255] = (uint8_t)x;
        log_table[x] = (uint8_t)i;
        x = x << 1 ^ (x & 128 ? POLYNOMIAL : 0);
    }
    for (int c = 0; c < 256; c++)
        for (int i = 0; i < 16; i++) {
            halves[c][0][i] = mul((uint8_t)c, (uint8_t)i);
            halves[c][1][i] = mul((uint8_t)c, (uint8_t)(i << 4));
        }
#ifdef HAVE_X86
    if (!g_getenv("TUXFS_PLAIN_RS")) {      /* for the tests */
        if (__builtin_cpu_supports("avx2"))
            add = add_avx2;
        else if (__builtin_cpu_supports("ssse3"))
            add = add_ssse3;
    }
#elif defined(__aarch64__)
    add = add_neon;
#endif
    return NULL;
}

void rs_init(void)
{
    static GOnce once = G_ONCE_INIT;
    g_once(&once, make_tables, NULL);
}

uint8_t rs_coef(int row, int col)
{
    return inv((uint8_t)((255 - row) ^ col));   /* never 0, as row + col < 255 */
}

void rs_add(uint8_t *out, const uint8_t *in, uint8_t c, size_t n)
{
    if (c)
        add(out, in, c, n);
}

void rs_invert(const int *rows, const int *cols, int n, uint8_t *inverse)
{
    size_t w = (size_t)n;
    uint8_t *m = g_malloc(w * w);
    memset(inverse, 0, w * w);
    for (size_t i = 0; i < w; i++) {
        inverse[i * w + i] = 1;
        for (size_t j = 0; j < w; j++)
            m[i * w + j] = rs_coef(rows[i], cols[j]);
    }
    for (size_t c = 0; c < w; c++) {
        size_t p = c;
        while (!m[p * w + c])       /* there is one: the matrix is regular */
            p++;
        for (size_t j = 0; p != c && j < w; j++) {
            uint8_t t = m[p * w + j];
            m[p * w + j] = m[c * w + j];
            m[c * w + j] = t;
            t = inverse[p * w + j];
            inverse[p * w + j] = inverse[c * w + j];
            inverse[c * w + j] = t;
        }
        uint8_t f = inv(m[c * w + c]);
        for (size_t j = 0; j < w; j++) {
            m[c * w + j] = mul(m[c * w + j], f);
            inverse[c * w + j] = mul(inverse[c * w + j], f);
        }
        for (size_t i = 0; i < w; i++) {
            uint8_t g = m[i * w + c];
            if (i == c || !g)
                continue;
            for (size_t j = 0; j < w; j++) {
                m[i * w + j] ^= mul(m[c * w + j], g);
                inverse[i * w + j] ^= mul(inverse[c * w + j], g);
            }
        }
    }
    g_free(m);
}

/* ---- XXH64, seed 0 ------------------------------------------------------- */

#define P1 0x9E3779B185EBCA87ull
#define P2 0xC2B2AE3D27D4EB4Full
#define P3 0x165667B19E3779F9ull
#define P4 0x85EBCA77C2B2AE63ull
#define P5 0x27D4EB2F165667C5ull

static uint64_t rotl(uint64_t x, int r)
{
    return x << r | x >> (64 - r);
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return GUINT64_FROM_LE(v);
}

static uint64_t mix(uint64_t acc, uint64_t in)
{
    return rotl(acc + in * P2, 31) * P1;
}

uint64_t block_sum(const void *data, size_t n)
{
    const uint8_t *p = data, *end = p + n;
    uint64_t h = P5;
    if (n >= 32) {
        uint64_t v[4] = {P1 + P2, P2, 0, 0 - P1};
        for (; p + 32 <= end; p += 32)
            for (int i = 0; i < 4; i++)
                v[i] = mix(v[i], get64(p + 8 * i));
        h = rotl(v[0], 1) + rotl(v[1], 7) + rotl(v[2], 12) + rotl(v[3], 18);
        for (int i = 0; i < 4; i++)
            h = (h ^ mix(0, v[i])) * P1 + P4;
    }
    h += n;
    for (; p + 8 <= end; p += 8)
        h = rotl(h ^ mix(0, get64(p)), 27) * P1 + P4;
    if (p + 4 <= end) {
        uint32_t v;
        memcpy(&v, p, 4);
        h = rotl(h ^ GUINT32_FROM_LE(v) * P1, 23) * P2 + P3;
        p += 4;
    }
    for (; p < end; p++)
        h = rotl(h ^ *p * P5, 11) * P1;
    h = (h ^ h >> 33) * P2;
    h = (h ^ h >> 29) * P3;
    return h ^ h >> 32;
}
