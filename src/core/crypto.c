/* TuxFS - crypto primitives shared by the gocryptfs and CryFS backends.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Everything standard comes from OpenSSL's libcrypto. Written here because
 * libcrypto lacks it: EME, HChaCha20, a multi-threaded scrypt, and GCM/CFB over
 * the exotic block ciphers CryFS offers. */
#define _GNU_SOURCE
#include "crypto.h"

#include <errno.h>
#include <gio/gio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* A libcrypto call that fails here is a bug or memory exhaustion; carrying on
 * could write unencrypted or unreadable data. */
#define MUST(expr)                                                             \
    do {                                                                       \
        if ((expr) <= 0)                                                       \
            g_error("libcrypto failure at %s:%d: %s", __FILE__, __LINE__,      \
                    ERR_error_string(ERR_peek_last_error(), NULL));            \
    } while (0)

/* ======================================================================== */
/* Secrets and randomness                                                    */
/* ======================================================================== */

void crypto_init(void)
{
    static gsize once;
    if (g_once_init_enter(&once)) {
        /* Still usable if mlock() is refused (tiny RLIMIT_MEMLOCK). */
        CRYPTO_secure_malloc_init(1 << 18, 32);
        g_once_init_leave(&once, 1);
    }
}

void *secret_new(size_t n)
{
    crypto_init();
    void *p = OPENSSL_secure_zalloc(n);
    if (!p)
        g_error("out of locked memory for secrets");
    return p;
}

void secret_free(void *p, size_t n)
{
    if (p)
        OPENSSL_secure_clear_free(p, n);
}

void wipe(void *p, size_t n)
{
    if (p)
        OPENSSL_cleanse(p, n);
}

void random_bytes(void *p, size_t n)
{
    MUST(RAND_bytes(p, (int)n));
}

/* IVs are needed by the thousand; fetch them in batches. */
static void random_iv(uint8_t *p, size_t n)
{
    static _Thread_local uint8_t pool[960];
    static _Thread_local size_t left;
    if (left < n) {
        random_bytes(pool, sizeof pool);
        left = sizeof pool;
    }
    left -= n;
    memcpy(p, pool + left, n);
    memset(pool + left, 0, n);
}

/* ======================================================================== */
/* scrypt                                                                    */
/* ======================================================================== */

typedef uint32_t v4 __attribute__((vector_size(16)));

#if defined(__has_builtin)
#if __has_builtin(__builtin_shufflevector)
#define SHUF(v, a, b, c, d) __builtin_shufflevector(v, v, a, b, c, d)
#endif
#endif
#ifndef SHUF
#define SHUF(v, a, b, c, d) __builtin_shuffle(v, (v4){a, b, c, d})
#endif
#define ROTV(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

/* Salsa20/8 over a block whose words are stored along the diagonals. */
static inline void salsa20_8(v4 b[4])
{
    v4 x0 = b[0], x1 = b[1], x2 = b[2], x3 = b[3], t;
    for (int i = 0; i < 4; i++) {
        t = x0 + x3; x1 ^= ROTV(t, 7);
        t = x1 + x0; x2 ^= ROTV(t, 9);
        t = x2 + x1; x3 ^= ROTV(t, 13);
        t = x3 + x2; x0 ^= ROTV(t, 18);
        x1 = SHUF(x1, 3, 0, 1, 2);
        x2 = SHUF(x2, 2, 3, 0, 1);
        x3 = SHUF(x3, 1, 2, 3, 0);
        t = x0 + x1; x3 ^= ROTV(t, 7);
        t = x3 + x0; x2 ^= ROTV(t, 9);
        t = x2 + x3; x1 ^= ROTV(t, 13);
        t = x1 + x2; x0 ^= ROTV(t, 18);
        x1 = SHUF(x1, 1, 2, 3, 0);
        x2 = SHUF(x2, 2, 3, 0, 1);
        x3 = SHUF(x3, 3, 0, 1, 2);
    }
    b[0] += x0;
    b[1] += x1;
    b[2] += x2;
    b[3] += x3;
}

/* out = BlockMix(in ^ mask), mask optional. r blocks of 2*64 bytes. */
static void blockmix(const v4 *in, const v4 *mask, v4 *out, size_t r)
{
    size_t last = (2 * r - 1) * 4;
    v4 x[4];
    for (int k = 0; k < 4; k++)
        x[k] = mask ? in[last + k] ^ mask[last + k] : in[last + k];
    for (size_t i = 0; i < 2 * r; i++) {
        const v4 *b = in + i * 4;
        v4 *o = out + ((i & 1) ? r + i / 2 : i / 2) * 4;
        for (int k = 0; k < 4; k++)
            x[k] ^= mask ? b[k] ^ mask[i * 4 + k] : b[k];
        salsa20_8(x);
        memcpy(o, x, sizeof x);
    }
}

static inline uint64_t integerify(const v4 *x, size_t r)
{
    const v4 *last = x + (2 * r - 1) * 4;
    return ((uint64_t)last[3][1] << 32) | last[0][0];
}

static void smix(uint8_t *b, size_t r, uint64_t n, v4 *v, v4 *x, v4 *y)
{
    size_t words = 32 * r, vecs = 8 * r;
    uint32_t *w = (uint32_t *)x;
    for (size_t k = 0; k < words; k += 16)
        for (size_t i = 0; i < 16; i++) {
            uint32_t t;
            memcpy(&t, b + 4 * (k + (i * 5) % 16), 4);
            w[k + i] = GUINT32_FROM_LE(t);
        }
    for (uint64_t i = 0; i < n; i += 2) {
        memcpy(v + i * vecs, x, vecs * sizeof(v4));
        blockmix(x, NULL, y, r);
        memcpy(v + (i + 1) * vecs, y, vecs * sizeof(v4));
        blockmix(y, NULL, x, r);
    }
    for (uint64_t i = 0; i < n; i += 2) {
        blockmix(x, v + (integerify(x, r) & (n - 1)) * vecs, y, r);
        blockmix(y, v + (integerify(y, r) & (n - 1)) * vecs, x, r);
    }
    for (size_t k = 0; k < words; k += 16)
        for (size_t i = 0; i < 16; i++) {
            uint32_t t = GUINT32_TO_LE(w[k + i]);
            memcpy(b + 4 * (k + (i * 5) % 16), &t, 4);
        }
}

typedef struct {
    uint8_t *b;
    size_t   r;
    uint64_t n;
    uint32_t p;
    gint     next;      /* next lane to run */
    gint     failed;
} ScryptJob;

static gpointer scrypt_worker(gpointer data)
{
    ScryptJob *job = data;
    size_t vlen = 128 * job->r * (size_t)job->n, xlen = 128 * job->r;
    v4 *v = mmap(NULL, vlen, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    v4 *x = NULL;
    if (v == MAP_FAILED || posix_memalign((void **)&x, 64, 2 * xlen)) {
        g_atomic_int_set(&job->failed, 1);
        if (v != MAP_FAILED)
            munmap(v, vlen);
        return NULL;
    }
    madvise(v, vlen, MADV_HUGEPAGE);
    madvise(v, vlen, MADV_DONTDUMP);
    for (;;) {
        guint lane = (guint)g_atomic_int_add(&job->next, 1);
        if (lane >= job->p)
            break;
        smix(job->b + lane * xlen, job->r, job->n, v, x, x + 8 * job->r);
    }
    wipe(x, 2 * xlen);
    free(x);
    munmap(v, vlen);
    return NULL;
}

static uint64_t memory_available(void)
{
    uint64_t kb = 0;
    char line[128];
    FILE *f = fopen("/proc/meminfo", "re");
    if (!f)
        return UINT64_MAX;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %" G_GUINT64_FORMAT, &kb) == 1)
            break;
    fclose(f);
    return kb ? kb * 1024 : UINT64_MAX;
}

bool kdf_scrypt(const void *pass, size_t pass_len,
                const uint8_t *salt, size_t salt_len,
                uint64_t n, uint32_t r, uint32_t p,
                uint8_t *out, size_t out_len, GError **error)
{
    /* The parameters come from a config file, so bound them before trusting
     * them with memory or time. */
    if (n < 2 || (n & (n - 1)) || r < 1 || p < 1 || r > 1024 || p > 1024 ||
        n > (UINT64_C(1) << 32) || (uint64_t)r * p >= (1 << 30)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "The key derivation parameters are not valid.");
        return false;
    }
    uint64_t lane_mem = UINT64_C(128) * r * n, avail = memory_available();
    if (lane_mem > avail) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                    "Unlocking needs %" G_GUINT64_FORMAT
                    " MB of free memory, which this computer does not have.",
                    lane_mem / 1000000);
        return false;
    }

    size_t b_len = (size_t)128 * r * p;
    uint8_t *b = g_malloc(b_len);
    MUST(PKCS5_PBKDF2_HMAC(pass, (int)pass_len, salt, (int)salt_len, 1,
                           EVP_sha256(), (int)b_len, b));

    uint64_t lanes = MIN(MIN((uint64_t)p, g_get_num_processors()),
                         MAX(avail / 4 * 3 / lane_mem, 1));
    ScryptJob job = {.b = b, .r = r, .n = n, .p = p};
    GThread *threads[64];
    lanes = MIN(lanes, G_N_ELEMENTS(threads));
    for (uint64_t i = 1; i < lanes; i++)
        threads[i] = g_thread_new("scrypt", scrypt_worker, &job);
    scrypt_worker(&job);
    for (uint64_t i = 1; i < lanes; i++)
        g_thread_join(threads[i]);

    /* A worker that could not get memory left its lanes to the others; only
     * give up if nobody could do the work. */
    bool ok = !g_atomic_int_get(&job.failed) ||
              (guint)g_atomic_int_get(&job.next) >= p;
    if (ok)
        MUST(PKCS5_PBKDF2_HMAC(pass, (int)pass_len, b, (int)b_len, 1,
                               EVP_sha256(), (int)out_len, out));
    else
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                            "Not enough memory to derive the key.");
    wipe(b, b_len);
    g_free(b);
    return ok;
}

void sha256(const void *data, size_t len, uint8_t out[32])
{
    MUST(EVP_Digest(data, len, out, NULL, EVP_sha256(), NULL));
}

void hkdf_sha256(const uint8_t *key, size_t key_len, const char *info,
                 uint8_t *out, size_t out_len)
{
    static const uint8_t zero_salt[32];
    uint8_t prk[32], t[32];
    unsigned len;
    size_t info_len = strlen(info), done = 0, t_len = 0;
    MUST(HMAC(EVP_sha256(), zero_salt, sizeof zero_salt, key, key_len, prk,
              &len) != NULL);
    uint8_t *msg = g_malloc(32 + info_len + 1);
    for (uint8_t i = 1; done < out_len; i++) {
        memcpy(msg, t, t_len);
        memcpy(msg + t_len, info, info_len);
        msg[t_len + info_len] = i;
        MUST(HMAC(EVP_sha256(), prk, 32, msg, t_len + info_len + 1, t, &len) !=
             NULL);
        t_len = 32;
        size_t take = MIN(out_len - done, t_len);
        memcpy(out + done, t, take);
        done += take;
    }
    wipe(prk, sizeof prk);
    wipe(t, sizeof t);
    wipe(msg, 32 + info_len + 1);
    g_free(msg);
}

/* ======================================================================== */
/* Reusable cipher contexts                                                  */
/* ======================================================================== */

/* Setting up a keyed context costs more than sealing a small block, so idle
 * ones are kept. One pool per direction. */
typedef struct {
    GMutex     lock;
    GPtrArray *idle;
} CtxPool;

static void pool_init(CtxPool *p)
{
    g_mutex_init(&p->lock);
    p->idle = g_ptr_array_new_with_free_func(
        (GDestroyNotify)EVP_CIPHER_CTX_free);
}

static void pool_clear(CtxPool *p)
{
    g_ptr_array_unref(p->idle);
    g_mutex_clear(&p->lock);
}

static EVP_CIPHER_CTX *pool_take(CtxPool *p)
{
    g_mutex_lock(&p->lock);
    EVP_CIPHER_CTX *ctx =
        p->idle->len ? g_ptr_array_steal_index(p->idle, p->idle->len - 1)
                     : NULL;
    g_mutex_unlock(&p->lock);
    return ctx;
}

static void pool_give(CtxPool *p, EVP_CIPHER_CTX *ctx)
{
    g_mutex_lock(&p->lock);
    g_ptr_array_add(p->idle, ctx);
    g_mutex_unlock(&p->lock);
}

/* ======================================================================== */
/* GCM and CFB over arbitrary block ciphers                                  */
/* ======================================================================== */

typedef struct {
    uint64_t hi[16], lo[16];
} GhashTable;

static void ghash_table(GhashTable *t, const uint8_t h[16])
{
    uint64_t vh, vl;
    memcpy(&vh, h, 8);
    memcpy(&vl, h + 8, 8);
    vh = GUINT64_FROM_BE(vh);
    vl = GUINT64_FROM_BE(vl);
    t->hi[0] = t->lo[0] = 0;
    t->hi[8] = vh;
    t->lo[8] = vl;
    for (int i = 4; i > 0; i >>= 1) {
        uint64_t carry = (vl & 1) ? UINT64_C(0xe100000000000000) : 0;
        vl = (vh << 63) | (vl >> 1);
        vh = (vh >> 1) ^ carry;
        t->hi[i] = vh;
        t->lo[i] = vl;
    }
    for (int i = 2; i <= 8; i *= 2)
        for (int j = 1; j < i; j++) {
            t->hi[i + j] = t->hi[i] ^ t->hi[j];
            t->lo[i + j] = t->lo[i] ^ t->lo[j];
        }
}

static void ghash_mul(const GhashTable *t, uint8_t x[16])
{
    static const uint16_t reduce[16] = {
        0x0000, 0x1c20, 0x3840, 0x2460, 0x7080, 0x6ca0, 0x48c0, 0x54e0,
        0xe100, 0xfd20, 0xd940, 0xc560, 0x9180, 0x8da0, 0xa9c0, 0xb5e0};
    uint8_t lo = x[15] & 0xf;
    uint64_t zh = t->hi[lo], zl = t->lo[lo];
    for (int i = 15; i >= 0; i--) {
        lo = x[i] & 0xf;
        uint8_t hi = x[i] >> 4, rem;
        if (i != 15) {
            rem = zl & 0xf;
            zl = (zh << 60) | (zl >> 4);
            zh = (zh >> 4) ^ ((uint64_t)reduce[rem] << 48);
            zh ^= t->hi[lo];
            zl ^= t->lo[lo];
        }
        rem = zl & 0xf;
        zl = (zh << 60) | (zl >> 4);
        zh = (zh >> 4) ^ ((uint64_t)reduce[rem] << 48);
        zh ^= t->hi[hi];
        zl ^= t->lo[hi];
    }
    zh = GUINT64_TO_BE(zh);
    zl = GUINT64_TO_BE(zl);
    memcpy(x, &zh, 8);
    memcpy(x + 8, &zl, 8);
}

static void ghash_update(const GhashTable *t, uint8_t y[16],
                         const uint8_t *data, size_t len)
{
    while (len) {
        size_t n = MIN(len, 16);
        for (size_t i = 0; i < n; i++)
            y[i] ^= data[i];
        ghash_mul(t, y);
        data += n;
        len -= n;
    }
}

static void ghash_lengths(const GhashTable *t, uint8_t y[16], uint64_t a,
                          uint64_t c)
{
    uint64_t len[2] = {GUINT64_TO_BE(a * 8), GUINT64_TO_BE(c * 8)};
    ghash_update(t, y, (uint8_t *)len, 16);
}

/* ======================================================================== */
/* Sealer                                                                    */
/* ======================================================================== */

struct Sealer {
    SealKind     kind;
    size_t       iv_len, tag_len, key_len;
    uint8_t     *key;                   /* locked memory */
    EVP_CIPHER  *evp;
    CtxPool      enc, dec;
    const BlockCipher *bc;
    void        *bc_ctx;                /* locked memory */
    GhashTable  *gh;                    /* locked memory */
};

static inline uint32_t load32_le(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return GUINT32_FROM_LE(v);
}

#define ROTL32(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define QR(a, b, c, d)                                                         \
    a += b; d = ROTL32(d ^ a, 16);                                             \
    c += d; b = ROTL32(b ^ c, 12);                                             \
    a += b; d = ROTL32(d ^ a, 8);                                              \
    c += d; b = ROTL32(b ^ c, 7)

/* Turns the 32-byte key and the first 16 nonce bytes into a one-time key for
 * plain ChaCha20-Poly1305 (draft-irtf-cfrg-xchacha, section 2.2). */
static void hchacha20(uint8_t out[32], const uint8_t key[32],
                      const uint8_t nonce[16])
{
    uint32_t x[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    for (int i = 0; i < 8; i++)
        x[4 + i] = load32_le(key + 4 * i);
    for (int i = 0; i < 4; i++)
        x[12 + i] = load32_le(nonce + 4 * i);
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 4; i++) {
        uint32_t a = GUINT32_TO_LE(x[i]), b = GUINT32_TO_LE(x[12 + i]);
        memcpy(out + 4 * i, &a, 4);
        memcpy(out + 16 + 4 * i, &b, 4);
    }
    wipe(x, sizeof x);
}

Sealer *sealer_new(SealKind kind, const BlockCipher *bc, const uint8_t *key,
                   size_t key_len, size_t iv_len)
{
    Sealer *s = g_new0(Sealer, 1);
    const char *name = NULL;
    s->kind = kind;
    s->iv_len = iv_len;
    s->key_len = key_len;
    s->tag_len = (kind == SEAL_AES_CFB || kind == SEAL_BLOCK_CFB) ? 0 : 16;
    s->key = secret_new(key_len);
    memcpy(s->key, key, key_len);
    pool_init(&s->enc);
    pool_init(&s->dec);
    switch (kind) {
    case SEAL_AES_GCM:
        name = key_len == 16 ? "AES-128-GCM" : "AES-256-GCM";
        break;
    case SEAL_AES_CFB:
        name = key_len == 16 ? "AES-128-CFB" : "AES-256-CFB";
        break;
    case SEAL_XCHACHA20_POLY1305:
        name = "ChaCha20-Poly1305";
        break;
    case SEAL_AES_SIV:
        name = "AES-256-SIV";
        break;
    case SEAL_BLOCK_GCM:
    case SEAL_BLOCK_CFB:
        s->bc = bc;
        s->bc_ctx = secret_new(bc->ctx_size);
        bc->setkey(s->bc_ctx, key, key_len);
        if (kind == SEAL_BLOCK_GCM) {
            uint8_t h[16] = {0};
            bc->encrypt(s->bc_ctx, h, h);
            s->gh = secret_new(sizeof *s->gh);
            ghash_table(s->gh, h);
            wipe(h, sizeof h);
        }
        break;
    }
    if (name) {
        s->evp = EVP_CIPHER_fetch(NULL, name, NULL);
        MUST(s->evp != NULL);
    }
    return s;
}

void sealer_free(Sealer *s)
{
    if (!s)
        return;
    pool_clear(&s->enc);
    pool_clear(&s->dec);
    EVP_CIPHER_free(s->evp);
    secret_free(s->key, s->key_len);
    if (s->bc)
        secret_free(s->bc_ctx, s->bc->ctx_size);
    secret_free(s->gh, sizeof *s->gh);
    g_free(s);
}

size_t sealer_overhead(const Sealer *s)
{
    return s->iv_len + s->tag_len;
}

size_t sealer_iv_len(const Sealer *s)
{
    return s->iv_len;
}

/* A context ready to process one message with the given IV. */
static EVP_CIPHER_CTX *evp_begin(Sealer *s, bool enc, const uint8_t *iv)
{
    EVP_CIPHER_CTX *ctx = pool_take(enc ? &s->enc : &s->dec);
    bool fresh = !ctx;
    if (fresh) {
        ctx = EVP_CIPHER_CTX_new();
        MUST(ctx != NULL);
        MUST(EVP_CipherInit_ex(ctx, s->evp, NULL, NULL, NULL, enc));
    }
    switch (s->kind) {
    case SEAL_AES_GCM:
        if (fresh)
            MUST(EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_IVLEN,
                                     (int)s->iv_len, NULL));
        /* fall through */
    case SEAL_AES_CFB:
        MUST(EVP_CipherInit_ex(ctx, NULL, NULL, fresh ? s->key : NULL, iv,
                               enc));
        break;
    case SEAL_XCHACHA20_POLY1305: {
        uint8_t subkey[32], nonce[12] = {0};
        hchacha20(subkey, s->key, iv);
        memcpy(nonce + 4, iv + 16, 8);
        MUST(EVP_CipherInit_ex(ctx, NULL, NULL, subkey, nonce, enc));
        wipe(subkey, sizeof subkey);
        break;
    }
    default: /* AES-SIV keeps per-message state in the keyed context */
        MUST(EVP_CipherInit_ex(ctx, NULL, NULL, s->key, NULL, enc));
        break;
    }
    return ctx;
}

static void block_ctr(const Sealer *s, const uint8_t j0[16], const uint8_t *in,
                      size_t len, uint8_t *out)
{
    uint8_t ctr[16], ks[16];
    uint32_t c;
    memcpy(ctr, j0, 16);
    memcpy(&c, ctr + 12, 4);
    c = GUINT32_FROM_BE(c);
    while (len) {
        c++;                    /* not inside the macro, which may repeat it */
        uint32_t be = GUINT32_TO_BE(c);
        memcpy(ctr + 12, &be, 4);
        s->bc->encrypt(s->bc_ctx, ctr, ks);
        size_t n = MIN(len, 16);
        for (size_t i = 0; i < n; i++)
            out[i] = in[i] ^ ks[i];
        in += n;
        out += n;
        len -= n;
    }
    wipe(ks, sizeof ks);
}

static void block_gcm_j0(const Sealer *s, const uint8_t *iv, uint8_t j0[16])
{
    memset(j0, 0, 16);
    if (s->iv_len == 12) {
        memcpy(j0, iv, 12);
        j0[15] = 1;
    } else {
        ghash_update(s->gh, j0, iv, s->iv_len);
        ghash_lengths(s->gh, j0, 0, s->iv_len);
    }
}

static void block_gcm_tag(const Sealer *s, const uint8_t j0[16],
                          const uint8_t *aad, size_t aad_len,
                          const uint8_t *ct, size_t len, uint8_t tag[16])
{
    uint8_t mask[16];
    memset(tag, 0, 16);
    ghash_update(s->gh, tag, aad, aad_len);
    ghash_update(s->gh, tag, ct, len);
    ghash_lengths(s->gh, tag, aad_len, len);
    s->bc->encrypt(s->bc_ctx, j0, mask);
    for (int i = 0; i < 16; i++)
        tag[i] ^= mask[i];
}

static void block_cfb(const Sealer *s, bool enc, const uint8_t *iv,
                      const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t reg[16], ks[16];
    memcpy(reg, iv, 16);
    while (len) {
        size_t n = MIN(len, 16);
        s->bc->encrypt(s->bc_ctx, reg, ks);
        for (size_t i = 0; i < n; i++)
            out[i] = in[i] ^ ks[i];
        if (n == 16)
            memcpy(reg, enc ? out : in, 16);
        in += n;
        out += n;
        len -= n;
    }
    wipe(ks, sizeof ks);
}

void sealer_seal(Sealer *s, const uint8_t *aad, size_t aad_len,
                 const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t *iv = out, *body = out + s->iv_len;
    int n;
    random_iv(iv, s->iv_len);

    if (s->kind == SEAL_BLOCK_GCM) {
        uint8_t j0[16];
        block_gcm_j0(s, iv, j0);
        block_ctr(s, j0, in, len, body);
        block_gcm_tag(s, j0, aad, aad_len, body, len, body + len);
        return;
    }
    if (s->kind == SEAL_BLOCK_CFB) {
        block_cfb(s, true, iv, in, len, body);
        return;
    }

    EVP_CIPHER_CTX *ctx = evp_begin(s, true, iv);
    if (aad_len)
        MUST(EVP_EncryptUpdate(ctx, NULL, &n, aad, (int)aad_len));
    if (s->kind == SEAL_AES_SIV) {
        /* RFC 5297: the nonce is the last associated-data element. */
        MUST(EVP_EncryptUpdate(ctx, NULL, &n, iv, (int)s->iv_len));
        body += s->tag_len;
    }
    MUST(EVP_EncryptUpdate(ctx, body, &n, in, (int)len));
    MUST(EVP_EncryptFinal_ex(ctx, body + n, &n));
    if (s->tag_len)
        MUST(EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, (int)s->tag_len,
                                 s->kind == SEAL_AES_SIV ? body - s->tag_len
                                                         : body + len));
    pool_give(&s->enc, ctx);
}

bool sealer_open(Sealer *s, const uint8_t *aad, size_t aad_len,
                 const uint8_t *in, size_t len, uint8_t *out)
{
    size_t over = sealer_overhead(s);
    if (len < over)
        return false;
    len -= over;
    const uint8_t *iv = in, *body = in + s->iv_len, *tag = body + len;
    bool ok = true;
    int n;

    if (s->kind == SEAL_BLOCK_GCM) {
        uint8_t j0[16], want[16];
        block_gcm_j0(s, iv, j0);
        block_gcm_tag(s, j0, aad, aad_len, body, len, want);
        if (CRYPTO_memcmp(want, tag, 16))
            return false;
        block_ctr(s, j0, body, len, out);
        return true;
    }
    if (s->kind == SEAL_BLOCK_CFB) {
        block_cfb(s, false, iv, body, len, out);
        return true;
    }

    EVP_CIPHER_CTX *ctx = evp_begin(s, false, iv);
    if (s->kind == SEAL_AES_SIV) {
        tag = body;
        body += s->tag_len;
        MUST(EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, (int)s->tag_len,
                                 (void *)tag));
    }
    if (aad_len)
        MUST(EVP_DecryptUpdate(ctx, NULL, &n, aad, (int)aad_len));
    if (s->kind == SEAL_AES_SIV) {
        MUST(EVP_DecryptUpdate(ctx, NULL, &n, iv, (int)s->iv_len));
        /* SIV verifies as part of this call. */
        ok = EVP_DecryptUpdate(ctx, out, &n, body, (int)len) > 0;
    } else {
        MUST(EVP_DecryptUpdate(ctx, out, &n, body, (int)len));
        if (s->tag_len)
            MUST(EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG,
                                     (int)s->tag_len, (void *)tag));
    }
    if (ok && s->tag_len)
        ok = EVP_DecryptFinal_ex(ctx, out + n, &n) > 0;
    if (!ok) {
        ERR_clear_error();
        wipe(out, len);
    }
    pool_give(&s->dec, ctx);
    return ok;
}

/* ======================================================================== */
/* EME                                                                       */
/* ======================================================================== */

/* ECB-Mix-ECB (Halevi & Rogaway 2003), as used by github.com/rfjakob/eme. */

#define EME_MAX_BLOCKS 128

struct Eme {
    uint8_t   *key;                         /* locked memory, 32 bytes */
    uint8_t  (*l)[16];                      /* 2^i * AES(0), locked memory */
    CtxPool    enc, dec;
};

static void mul2(uint8_t b[16])
{
    uint8_t carry = b[15] >> 7;
    for (int i = 15; i > 0; i--)
        b[i] = (uint8_t)(b[i] << 1) | (b[i - 1] >> 7);
    b[0] = (uint8_t)(b[0] << 1) ^ (carry ? 0x87 : 0);
}

static inline void xor16(uint8_t *d, const uint8_t *a)
{
    for (int i = 0; i < 16; i++)
        d[i] ^= a[i];
}

static EVP_CIPHER_CTX *eme_ctx(Eme *e, bool enc)
{
    EVP_CIPHER_CTX *ctx = pool_take(enc ? &e->enc : &e->dec);
    if (!ctx) {
        ctx = EVP_CIPHER_CTX_new();
        MUST(ctx != NULL);
        MUST(EVP_CipherInit_ex(ctx, EVP_aes_256_ecb(), NULL, e->key, NULL,
                               enc));
        MUST(EVP_CIPHER_CTX_set_padding(ctx, 0));
    }
    return ctx;
}

Eme *eme_new(const uint8_t key[32])
{
    Eme *e = g_new0(Eme, 1);
    int n;
    e->key = secret_new(32);
    memcpy(e->key, key, 32);
    pool_init(&e->enc);
    pool_init(&e->dec);
    e->l = secret_new(EME_MAX_BLOCKS * 16);
    EVP_CIPHER_CTX *ctx = eme_ctx(e, true);
    MUST(EVP_CipherUpdate(ctx, e->l[0], &n, e->l[0], 16));
    pool_give(&e->enc, ctx);
    mul2(e->l[0]);
    for (int i = 1; i < EME_MAX_BLOCKS; i++) {
        memcpy(e->l[i], e->l[i - 1], 16);
        mul2(e->l[i]);
    }
    return e;
}

void eme_free(Eme *e)
{
    if (!e)
        return;
    pool_clear(&e->enc);
    pool_clear(&e->dec);
    secret_free(e->key, 32);
    secret_free(e->l, EME_MAX_BLOCKS * 16);
    g_free(e);
}

void eme_transform(Eme *e, bool encrypt, const uint8_t iv[16], uint8_t *c,
                   size_t len)
{
    size_t m = len / 16;
    uint8_t mp[16], mc[16], t[16];
    int n;
    g_assert(len % 16 == 0 && m > 0 && m <= EME_MAX_BLOCKS);
    EVP_CIPHER_CTX *ctx = eme_ctx(e, encrypt);

    for (size_t j = 0; j < m; j++)
        xor16(c + j * 16, e->l[j]);
    MUST(EVP_CipherUpdate(ctx, c, &n, c, (int)len));

    memcpy(mp, iv, 16);
    for (size_t j = 0; j < m; j++)
        xor16(mp, c + j * 16);
    MUST(EVP_CipherUpdate(ctx, mc, &n, mp, 16));

    memcpy(t, mp, 16);
    xor16(t, mc);
    for (size_t j = 1; j < m; j++) {
        mul2(t);
        xor16(c + j * 16, t);
    }
    memcpy(c, mc, 16);
    xor16(c, iv);
    for (size_t j = 1; j < m; j++)
        xor16(c, c + j * 16);

    MUST(EVP_CipherUpdate(ctx, c, &n, c, (int)len));
    for (size_t j = 0; j < m; j++)
        xor16(c + j * 16, e->l[j]);
    pool_give(encrypt ? &e->enc : &e->dec, ctx);
}

/* ======================================================================== */
/* Encodings                                                                 */
/* ======================================================================== */

static const char b64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

char *b64url_encode(const uint8_t *d, size_t len, bool padded)
{
    char *out = g_malloc((len + 2) / 3 * 4 + 1), *o = out;
    for (size_t i = 0; i < len; i += 3) {
        size_t n = MIN(len - i, 3);
        uint32_t v = (uint32_t)d[i] << 16 | (n > 1 ? d[i + 1] << 8 : 0) |
                     (n > 2 ? d[i + 2] : 0);
        *o++ = b64_alphabet[v >> 18];
        *o++ = b64_alphabet[(v >> 12) & 63];
        if (n > 1)
            *o++ = b64_alphabet[(v >> 6) & 63];
        else if (padded)
            *o++ = '=';
        if (n > 2)
            *o++ = b64_alphabet[v & 63];
        else if (padded)
            *o++ = '=';
    }
    *o = 0;
    return out;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

uint8_t *b64url_decode(const char *s, size_t slen, bool padded, size_t *len)
{
    if (padded) {
        if (slen % 4)
            return NULL;
        for (int i = 0; i < 2 && slen && s[slen - 1] == '='; i++)
            slen--;
    }
    if (slen % 4 == 1)
        return NULL;
    uint8_t *out = g_malloc(slen / 4 * 3 + 3), *o = out;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < slen; i++) {
        int v = b64_value(s[i]);
        if (v < 0) {
            g_free(out);
            return NULL;
        }
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            *o++ = (uint8_t)(acc >> bits);
        }
    }
    if (acc & ((1u << bits) - 1)) {     /* two names must not decode alike */
        g_free(out);
        return NULL;
    }
    *len = (size_t)(o - out);
    return out;
}

char *hex_encode(const uint8_t *d, size_t len, bool upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char *out = g_malloc(len * 2 + 1);
    for (size_t i = 0; i < len; i++) {
        out[2 * i] = digits[d[i] >> 4];
        out[2 * i + 1] = digits[d[i] & 15];
    }
    out[len * 2] = 0;
    return out;
}

bool hex_decode(const char *s, uint8_t *out, size_t out_len)
{
    if (strlen(s) != out_len * 2)
        return false;
    for (size_t i = 0; i < out_len; i++) {
        int a = g_ascii_xdigit_value(s[2 * i]);
        int b = g_ascii_xdigit_value(s[2 * i + 1]);
        if (a < 0 || b < 0)
            return false;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}
