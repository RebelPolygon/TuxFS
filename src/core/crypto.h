/* TuxFS - crypto primitives shared by the gocryptfs and CryFS backends.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_CRYPTO_H
#define TUXFS_CRYPTO_H

#include <glib.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- secrets and randomness ------------------------------------------- */

void  crypto_init(void);
void *secret_new(size_t n);              /* zeroed, locked, not dumped */
void  secret_free(void *p, size_t n);    /* wipes; NULL is fine */
void  wipe(void *p, size_t n);
void  random_bytes(void *p, size_t n);

/* ---- key derivation --------------------------------------------------- */

/* scrypt (RFC 7914). Runs the p lanes in parallel when memory allows:
 * CryFS uses p=8 with 512 MiB per lane. */
bool kdf_scrypt(const void *pass, size_t pass_len,
                const uint8_t *salt, size_t salt_len,
                uint64_t n, uint32_t r, uint32_t p,
                uint8_t *out, size_t out_len, GError **error);

void sha256(const void *data, size_t len, uint8_t out[32]);
/* HKDF-SHA256 with an empty salt (RFC 5869). */
void hkdf_sha256(const uint8_t *key, size_t key_len, const char *info,
                 uint8_t *out, size_t out_len);

/* ---- sealed messages --------------------------------------------------- */

/* Every sealed message carries its own random IV:
 *     iv | ciphertext | tag          (AES-SIV: iv | tag | ciphertext) */
typedef enum {
    SEAL_AES_GCM,               /* key 16 or 32, iv 12 or 16 */
    SEAL_XCHACHA20_POLY1305,    /* key 32, iv 24 */
    SEAL_AES_SIV,               /* key 64, iv 16 */
    SEAL_AES_CFB,               /* key 16 or 32, iv 16, NOT authenticated */
    SEAL_BLOCK_GCM,             /* any 128-bit block cipher below */
    SEAL_BLOCK_CFB,
} SealKind;

typedef struct {
    size_t ctx_size;
    void (*setkey)(void *ctx, const uint8_t *key, size_t len);
    void (*encrypt)(const void *ctx, const uint8_t in[16], uint8_t out[16]);
} BlockCipher;

extern const BlockCipher bc_twofish, bc_serpent, bc_cast256, bc_mars;

typedef struct Sealer Sealer;

Sealer *sealer_new(SealKind kind, const BlockCipher *bc,
                   const uint8_t *key, size_t key_len, size_t iv_len);
void    sealer_free(Sealer *s);
size_t  sealer_overhead(const Sealer *s);       /* iv + tag */
size_t  sealer_iv_len(const Sealer *s);

/* out must hold len + overhead bytes and must not overlap in. */
void sealer_seal(Sealer *s, const uint8_t *aad, size_t aad_len,
                 const uint8_t *in, size_t len, uint8_t *out);
/* len includes the overhead; out receives len - overhead bytes. Returns
 * false if the message is too short or was tampered with. */
bool sealer_open(Sealer *s, const uint8_t *aad, size_t aad_len,
                 const uint8_t *in, size_t len, uint8_t *out);

/* ---- EME wide-block encryption (gocryptfs file names) ------------------ */

typedef struct Eme Eme;

Eme *eme_new(const uint8_t key[32]);
void eme_free(Eme *e);
/* In place; len is a multiple of 16, at most 2048. */
void eme_transform(Eme *e, bool encrypt, const uint8_t iv[16],
                   uint8_t *data, size_t len);

/* ---- encodings --------------------------------------------------------- */

char    *b64url_encode(const uint8_t *data, size_t len, bool padded);
/* Strict: rejects stray bits, wrong padding and any foreign character. */
uint8_t *b64url_decode(const char *s, size_t slen, bool padded, size_t *len);
char    *hex_encode(const uint8_t *data, size_t len, bool upper);
bool     hex_decode(const char *s, uint8_t *out, size_t out_len);

#endif
