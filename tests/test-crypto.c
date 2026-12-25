/* TuxFS - checks the primitives against published vectors and OpenSSL.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>

#include "core/crypto.h"

static int failures;

static void check(const char *what, bool ok)
{
    printf("%-52s %s\n", what, ok ? "ok" : "FAILED");
    failures += !ok;
}

static uint8_t *unhex(const char *s, size_t *len)
{
    *len = strlen(s) / 2;
    uint8_t *b = g_malloc(*len + 1);
    g_assert(hex_decode(s, b, *len));
    return b;
}

static void test_scrypt(void)
{
    /* RFC 7914, section 12 */
    struct { const char *p, *s; uint64_t n; uint32_t r, par; const char *want; } v[] = {
        {"", "", 16, 1, 1, "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906"},
        {"password", "NaCl", 1024, 8, 16, "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640"},
        {"pleaseletmein", "SodiumChloride", 16384, 8, 1, "7023bdcb3afd7348461c06cd81fd38ebfda8fbba904f8e3ea9b543f6545da1f2d5432955613f0fcf62d49705242a9af9e61e85dc0d651e40dfcf017b45575887"},
    };
    uint8_t out[64], ref[88], mine[88];
    bool ok = true;
    for (size_t i = 0; i < G_N_ELEMENTS(v); i++) {
        kdf_scrypt(v[i].p, strlen(v[i].p), (const uint8_t *)v[i].s, strlen(v[i].s), v[i].n, v[i].r, v[i].par, out, 64, NULL);
        g_autofree char *h = hex_encode(out, 64, false);
        ok = ok && g_str_equal(h, v[i].want);
    }
    check("scrypt: RFC 7914 vectors", ok);
    ok = true;
    for (int i = 0; i < 40; i++) {
        uint8_t salt[32], pass[20];
        uint64_t n = UINT64_C(1) << g_random_int_range(1, 12);
        uint32_t r = (uint32_t)g_random_int_range(1, 10), p = (uint32_t)g_random_int_range(1, 10);
        random_bytes(salt, 32);
        random_bytes(pass, 20);
        EVP_PBE_scrypt((char *)pass, 20, salt, 32, n, r, p, 1ull << 32, ref, 88);
        kdf_scrypt(pass, 20, salt, 32, n, r, p, mine, 88, NULL);
        ok = ok && !memcmp(ref, mine, 88);
    }
    check("scrypt: 40 random parameter sets against OpenSSL", ok);
    GError *e = NULL;
    ok = !kdf_scrypt("x", 1, out, 32, 1000, 8, 1, mine, 32, &e) && e;
    g_clear_error(&e);
    check("scrypt: refuses N that is not a power of two", ok);
}

static void test_hkdf(void)
{
    /* RFC 5869, test case 3 (empty salt and info) */
    uint8_t ikm[22], out[42];
    memset(ikm, 0x0b, sizeof ikm);
    hkdf_sha256(ikm, sizeof ikm, "", out, sizeof out);
    g_autofree char *h = hex_encode(out, sizeof out, false);
    check("HKDF-SHA256: RFC 5869 vector", g_str_equal(h, "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8"));
}

static void test_xchacha(void)
{
    /* draft-irtf-cfrg-xchacha-03, appendix A.3.1 */
    size_t kl, al, ml;
    g_autofree uint8_t *key = unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", &kl);
    g_autofree uint8_t *aad = unhex("50515253c0c1c2c3c4c5c6c7", &al);
    g_autofree uint8_t *msg = unhex(
        "404142434445464748494a4b4c4d4e4f5051525354555657"
        "bd6d179d3e83d43b9576579493c0e939572a1700252bfaccbed2902c21396cbb"
        "731c7f1b0b4aa6440bf3a82f4eda7e39ae64c6708c54c216cb96b72e1213b452"
        "2f8c9ba40db5d945b11b69b982c1bb9e3f3fac2bc369488f76b2383565d3fff9"
        "21f9664c97637da9768812f615c68b13b52e"
        "c0875924c1c7987947deafd8780acf49", &ml);
    char out[200] = {0};
    Sealer *s = sealer_new(SEAL_XCHACHA20_POLY1305, NULL, key, 32, 24);
    bool ok = sealer_open(s, aad, al, msg, ml, (uint8_t *)out) &&
              g_str_has_prefix(out, "Ladies and Gentlemen of the class of '99") &&
              g_str_has_suffix(out, "sunscreen would be it.");
    sealer_free(s);
    check("XChaCha20-Poly1305: IRTF draft vector", ok);
}

static void block_vector(const char *name, const BlockCipher *bc, const char *key, const char *pt, const char *ct)
{
    size_t kl, pl;
    g_autofree uint8_t *k = unhex(key, &kl), *p = unhex(pt, &pl);
    uint8_t out[16];
    g_autofree void *ctx = g_malloc0(bc->ctx_size);
    bc->setkey(ctx, k, kl);
    bc->encrypt(ctx, p, out);
    g_autofree char *h = hex_encode(out, 16, false);
    g_autofree char *label = g_strdup_printf("%s-%zu: published vector", name, kl * 8);
    if (strcmp(h, ct))
        printf("  got  %s\n  want %s\n", h, ct);
    check(label, g_str_equal(h, ct));
}

/* AES as a BlockCipher, to test our generic GCM and CFB against OpenSSL's. */
static void aes_setkey(void *c, const uint8_t *k, size_t n)
{
    memcpy(c, &n, sizeof n);
    memcpy((uint8_t *)c + sizeof n, k, n);
}
static void aes_encrypt(const void *c, const uint8_t in[16], uint8_t out[16])
{
    size_t n;
    int l;
    memcpy(&n, c, sizeof n);
    EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
    EVP_EncryptInit_ex(x, n == 16 ? EVP_aes_128_ecb() : EVP_aes_256_ecb(), NULL, (const uint8_t *)c + sizeof n, NULL);
    EVP_EncryptUpdate(x, out, &l, in, 16);
    EVP_CIPHER_CTX_free(x);
}
static const BlockCipher bc_aes = {sizeof(size_t) + 32, aes_setkey, aes_encrypt};

static void test_generic_modes(void)
{
    bool gcm = true, cfb = true;
    for (int i = 0; i < 200; i++) {
        uint8_t key[32], aad[40], in[300], sealed[400], out[300];
        size_t kl = i & 1 ? 16 : 32, iv = i & 2 ? 12 : 16;
        size_t len = (size_t)g_random_int_range(0, 300), al = (size_t)g_random_int_range(0, 40);
        random_bytes(key, 32);
        random_bytes(aad, 40);
        random_bytes(in, 300);
        Sealer *a = sealer_new(SEAL_BLOCK_GCM, &bc_aes, key, kl, iv), *b = sealer_new(SEAL_AES_GCM, NULL, key, kl, iv);
        sealer_seal(a, aad, al, in, len, sealed);
        gcm = gcm && sealer_open(b, aad, al, sealed, len + iv + 16, out) && !memcmp(in, out, len);
        sealer_seal(b, aad, al, in, len, sealed);
        gcm = gcm && sealer_open(a, aad, al, sealed, len + iv + 16, out) && !memcmp(in, out, len);
        sealer_free(a);
        sealer_free(b);
        a = sealer_new(SEAL_BLOCK_CFB, &bc_aes, key, kl, 16);
        b = sealer_new(SEAL_AES_CFB, NULL, key, kl, 16);
        sealer_seal(a, NULL, 0, in, len, sealed);
        cfb = cfb && sealer_open(b, NULL, 0, sealed, len + 16, out) && !memcmp(in, out, len);
        sealer_seal(b, NULL, 0, in, len, sealed);
        cfb = cfb && sealer_open(a, NULL, 0, sealed, len + 16, out) && !memcmp(in, out, len);
        sealer_free(a);
        sealer_free(b);
    }
    check("generic GCM matches OpenSSL AES-GCM both ways", gcm);
    check("generic CFB matches OpenSSL AES-CFB both ways", cfb);
}

static void test_tamper(void)
{
    struct { const char *name; SealKind kind; const BlockCipher *bc; size_t key, iv; } k[] = {
        {"AES-GCM", SEAL_AES_GCM, NULL, 32, 16}, {"XChaCha20-Poly1305", SEAL_XCHACHA20_POLY1305, NULL, 32, 24},
        {"AES-SIV", SEAL_AES_SIV, NULL, 64, 16}, {"Twofish-GCM", SEAL_BLOCK_GCM, &bc_twofish, 32, 16}};
    for (size_t t = 0; t < G_N_ELEMENTS(k); t++) {
        uint8_t key[64], in[100], sealed[160], out[100], aad[24];
        bool ok = true;
        random_bytes(key, 64);
        random_bytes(in, 100);
        random_bytes(aad, 24);
        Sealer *s = sealer_new(k[t].kind, k[t].bc, key, k[t].key, k[t].iv);
        size_t n = 100 + sealer_overhead(s);
        for (int round = 0; round < 3; round++) {
            sealer_seal(s, aad, 24, in, 100, sealed);
            ok = ok && sealer_open(s, aad, 24, sealed, n, out) && !memcmp(in, out, 100);
            for (size_t i = 0; i < n; i++) {
                sealed[i] ^= 0x40;
                ok = ok && !sealer_open(s, aad, 24, sealed, n, out);
                sealed[i] ^= 0x40;
            }
            aad[5] ^= 1;
            ok = ok && !sealer_open(s, aad, 24, sealed, n, out);
            aad[5] ^= 1;
            ok = ok && !sealer_open(s, aad, 24, sealed, n - 1, out) && !sealer_open(s, aad, 24, sealed, 5, out);
            ok = ok && sealer_open(s, aad, 24, sealed, n, out);
        }
        sealer_free(s);
        g_autofree char *label = g_strdup_printf("%s: round trip, rejects every flipped byte", k[t].name);
        check(label, ok);
    }
}

static void test_eme(void)
{
    uint8_t key[32], iv[16], a[2048], b[2048];
    bool ok = true;
    random_bytes(key, 32);
    Eme *e = eme_new(key);
    for (size_t n = 16; n <= 2048; n += 16) {
        random_bytes(iv, 16);
        random_bytes(a, n);
        memcpy(b, a, n);
        eme_transform(e, true, iv, b, n);
        ok = ok && memcmp(a, b, n);
        eme_transform(e, false, iv, b, n);
        ok = ok && !memcmp(a, b, n);
    }
    eme_free(e);
    check("EME: round trip for 1 to 128 blocks", ok);
}

static void test_base64(void)
{
    bool ok = true;
    for (int i = 0; i < 2000; i++) {
        uint8_t d[60];
        size_t n = (size_t)g_random_int_range(0, 60), m;
        random_bytes(d, sizeof d);
        for (int pad = 0; pad < 2; pad++) {
            g_autofree char *s = b64url_encode(d, n, pad);
            g_autofree uint8_t *r = b64url_decode(s, strlen(s), pad, &m);
            ok = ok && r && m == n && !memcmp(r, d, n);
        }
    }
    size_t m;
    ok = ok && !b64url_decode("AB", 2, false, &m) && !b64url_decode("AA==", 4, false, &m) &&
         !b64url_decode("AA=", 3, true, &m) && !b64url_decode("A", 1, false, &m) && !b64url_decode("AA\n=", 4, true, &m) &&
         !b64url_decode("AAAA====", 8, true, &m) && !b64url_decode("AA+/", 4, false, &m);
    check("base64url: round trip and strictness", ok);
}

int main(void)
{
    crypto_init();
    test_scrypt();
    test_hkdf();
    test_xchacha();
    test_generic_modes();
    test_tamper();
    test_eme();
    test_base64();
    block_vector("Twofish", &bc_twofish, "00000000000000000000000000000000", "00000000000000000000000000000000", "9f589f5cf6122c32b6bfec2f2ae8c35a");
    block_vector("Twofish", &bc_twofish, "0123456789abcdeffedcba987654321000112233445566778899aabbccddeeff", "00000000000000000000000000000000", "37527be0052334b89f0cfccae87cfa20");
    block_vector("CAST", &bc_cast256, "2342bb9efa38542cbed0ac83940ac2988d7c47ce264908461cc1b5137ae6b604", "00000000000000000000000000000000", "4f6a2038286897b9c9870136553317fa");
    printf("%s\n", failures ? "SOME CHECKS FAILED" : "all crypto checks passed");
    return failures != 0;
}
