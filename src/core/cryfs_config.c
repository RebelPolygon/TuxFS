/* TuxFS - the cryfs.config file.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two layers, so that not even the cipher is visible (integers little-endian,
 * strings NUL-terminated):
 *
 *   outer: "cryfs.config;1;scrypt" | u64 size of the next | u64 N, u32 r,
 *          u32 p, salt | AES-256-GCM( pad1024( inner ) )
 *   inner: "cryfs.config.inner;0" | cipher name | cipher( pad900( JSON ) )
 *
 * padN(x) is u32 length | x | random bytes, N bytes in total. scrypt yields 88
 * bytes: 32 for the outer key and 56 the inner cipher takes its key from. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "cryfs.h"
#include "json.h"

#define OUTER_HEADER        "cryfs.config;1;scrypt"
#define OUTER_HEADER_OLD    "cryfs.config;0;scrypt"
#define INNER_HEADER        "cryfs.config.inner;0"
#define OUTER_PAD           1024
#define INNER_PAD           900
#define FORMAT_VERSION      "0.10"
#define DEFAULT_BLOCK_SIZE  16384
/* The CryFS release whose behaviour this implementation follows. The config
 * wants a release number here, and CryFS shows it to people. */
#define COMPATIBLE_VERSION  "1.0.3"

static const CryCipher ciphers[] = {
    {"xchacha20-poly1305", SEAL_XCHACHA20_POLY1305, NULL, 32, 24},
    {"aes-256-gcm", SEAL_AES_GCM, NULL, 32, 16},
    {"aes-256-cfb", SEAL_AES_CFB, NULL, 32, 16},
    {"aes-128-gcm", SEAL_AES_GCM, NULL, 16, 16},
    {"aes-128-cfb", SEAL_AES_CFB, NULL, 16, 16},
    {"twofish-256-gcm", SEAL_BLOCK_GCM, &bc_twofish, 32, 16},
    {"twofish-256-cfb", SEAL_BLOCK_CFB, &bc_twofish, 32, 16},
    {"twofish-128-gcm", SEAL_BLOCK_GCM, &bc_twofish, 16, 16},
    {"twofish-128-cfb", SEAL_BLOCK_CFB, &bc_twofish, 16, 16},
    {"serpent-256-gcm", SEAL_BLOCK_GCM, &bc_serpent, 32, 16},
    {"serpent-256-cfb", SEAL_BLOCK_CFB, &bc_serpent, 32, 16},
    {"serpent-128-gcm", SEAL_BLOCK_GCM, &bc_serpent, 16, 16},
    {"serpent-128-cfb", SEAL_BLOCK_CFB, &bc_serpent, 16, 16},
    {"cast-256-gcm", SEAL_BLOCK_GCM, &bc_cast256, 32, 16},
    {"cast-256-cfb", SEAL_BLOCK_CFB, &bc_cast256, 32, 16},
    {"mars-448-gcm", SEAL_BLOCK_GCM, &bc_mars, 56, 16},
    {"mars-448-cfb", SEAL_BLOCK_CFB, &bc_mars, 56, 16},
    {"mars-256-gcm", SEAL_BLOCK_GCM, &bc_mars, 32, 16},
    {"mars-256-cfb", SEAL_BLOCK_CFB, &bc_mars, 32, 16},
    {"mars-128-gcm", SEAL_BLOCK_GCM, &bc_mars, 16, 16},
    {"mars-128-cfb", SEAL_BLOCK_CFB, &bc_mars, 16, 16},
};

/* Offered for new volumes: like DroidFS, only those that detect tampering. */
const char *const cry_cipher_names[] = {
    "xchacha20-poly1305", "aes-256-gcm",     "aes-128-gcm",
    "twofish-256-gcm",    "twofish-128-gcm", "serpent-256-gcm",
    "serpent-128-gcm",    "cast-256-gcm",    "mars-448-gcm",
    "mars-256-gcm",       "mars-128-gcm",    NULL};

const CryCipher *cry_cipher_find(const char *name)
{
    for (size_t i = 0; i < G_N_ELEMENTS(ciphers); i++)
        if (g_str_equal(ciphers[i].name, name))
            return &ciphers[i];
    return NULL;
}

void cry_config_free(CryConfig *c)
{
    if (!c)
        return;
    secret_free(c->derived, CRY_DERIVED_KEY);
    secret_free(c->key, CRY_INNER_KEY);
    g_free(c->version);
    g_free(c->created_with);
    g_free(c->last_opened_with);
    g_free(c);
}

static CryConfig *config_alloc(void)
{
    CryConfig *c = g_new0(CryConfig, 1);
    c->derived = secret_new(CRY_DERIVED_KEY);
    c->key = secret_new(CRY_INNER_KEY);
    return c;
}

CryConfig *cry_config_new(const char *cipher, bool fast_kdf)
{
    CryConfig *c = config_alloc();
    c->cipher = cry_cipher_find(cipher ? cipher : cry_cipher_names[0]);
    g_assert(c->cipher);
    random_bytes(c->key, c->cipher->key_len);
    random_bytes(c->fs_id, sizeof c->fs_id);
    c->version = g_strdup(FORMAT_VERSION);
    c->created_with = g_strdup(COMPATIBLE_VERSION);
    c->last_opened_with = g_strdup(COMPATIBLE_VERSION);
    c->block_size = DEFAULT_BLOCK_SIZE;
    /* CryFS's defaults, and its much weaker test settings. */
    c->n = fast_kdf ? 1024 : 1048576;
    c->r = fast_kdf ? 1 : 4;
    c->p = fast_kdf ? 1 : 8;
    return c;
}

bool cry_config_set_password(CryConfig *c, const char *password,
                             GError **error)
{
    c->salt_len = 32;
    random_bytes(c->salt, c->salt_len);
    return kdf_scrypt(password, strlen(password), c->salt, c->salt_len, c->n,
                      c->r, c->p, c->derived, CRY_DERIVED_KEY, error);
}

/* ---- reading ---------------------------------------------------------------- */

typedef struct {
    const uint8_t *p, *end;
    bool ok;
} Reader;

static const char *read_string(Reader *r)
{
    const uint8_t *nul = r->ok ? memchr(r->p, 0, (size_t)(r->end - r->p)) : NULL;
    if (!nul) {
        r->ok = false;
        return "";
    }
    const char *s = (const char *)r->p;
    r->p = nul + 1;
    return s;
}

static uint64_t read_uint(Reader *r, size_t n)
{
    uint64_t v = 0;
    if (!r->ok || (size_t)(r->end - r->p) < n) {
        r->ok = false;
        return 0;
    }
    memcpy(&v, r->p, n);
    r->p += n;
    return GUINT64_FROM_LE(v);
}

/* Opens a sealed, padded message. The result is NUL-terminated, in locked
 * memory of *alloc bytes; NULL if it does not verify. */
static uint8_t *open_padded(Sealer *s, const uint8_t *in, size_t len,
                            size_t *out_len, size_t *alloc)
{
    size_t over = sealer_overhead(s);
    if (len < over + 4 || len > 1 << 16)
        return NULL;
    *alloc = len - over + 1;
    uint8_t *buf = secret_new(*alloc);
    uint32_t n;
    if (sealer_open(s, NULL, 0, in, len, buf)) {
        memcpy(&n, buf, 4);
        n = GUINT32_FROM_LE(n);
        if (n < len - over - 4) {
            memmove(buf, buf + 4, n);
            buf[n] = 0;
            *out_len = n;
            return buf;
        }
    }
    secret_free(buf, *alloc);
    return NULL;
}

/* Compares only major.minor, which is all that decides the format. */
static int compare_version(const char *a, const char *b)
{
    int ax = 0, ay = 0, bx = 0, by = 0;
    if (sscanf(a, "%d.%d", &ax, &ay) < 1)
        return -1;
    sscanf(b, "%d.%d", &bx, &by);
    return ax != bx ? ax - bx : ay - by;
}

static bool parse_json(CryConfig *c, const char *text, size_t len,
                       const char *cipher_name, GError **error)
{
    g_autoptr(Json) js = json_parse(text, len);
    const Json *j = json_get(js, "cryfs"), *mig = json_get(j, "migrations");
    const char *key = json_str(j, "key"), *cipher = json_str(j, "cipher");
    const char *root = json_str(j, "rootblob"), *id = json_str(j, "filesystemId");
    const char *version = json_str(j, "version");
    const char *has_versions = json_str(mig, "hasVersionNumbers");
    const char *has_parents = json_str(mig, "hasParentPointers");
    uint64_t client;

    if (!j || !key || !cipher || !g_str_equal(cipher, cipher_name)) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            CRY_CONF_NAME " is damaged.");
        return false;
    }
    if (!version || compare_version(version, FORMAT_VERSION) < 0 ||
        g_strcmp0(has_versions, "true") || g_strcmp0(has_parents, "true")) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                    "This volume has the old format of CryFS %s. Open it once "
                    "with CryFS 0.11 or 1.0, which converts it.",
                    version ? version : "0.8");
        return false;
    }
    if (compare_version(version, FORMAT_VERSION) > 0) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                    "This volume needs CryFS %s or later. Its format is newer "
                    "than what TuxFS supports.", version);
        return false;
    }
    if (!hex_decode(key, c->key, c->cipher->key_len) || !root ||
        !hex_decode(root, c->root.b, 16) || !id ||
        !hex_decode(id, c->fs_id, 16) ||
        !json_u64(j, "blocksizeBytes", &c->block_size) ||
        c->block_size < 256 || c->block_size > 64 << 20) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            CRY_CONF_NAME " has invalid contents.");
        return false;
    }
    c->version = g_strdup(version);
    c->created_with = g_strdup(json_str(j, "createdWithVersion") ?: version);
    c->last_opened_with =
        g_strdup(json_str(j, "lastOpenedWithVersion") ?: version);
    if (json_u64(j, "exclusiveClientId", &client)) {
        c->exclusive = true;
        c->exclusive_client = (uint32_t)client;
    }
    return true;
}

CryConfig *cry_config_load(const char *dir, const VaultSecret *secret,
                           GError **error)
{
    g_autoptr(CryConfig) c = config_alloc();
    g_autofree uint8_t *raw = NULL;
    size_t len = 0;
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool got = dfd >= 0 && read_file_at(dfd, CRY_CONF_NAME, 1 << 16, &raw, &len);
    int err = errno;
    if (dfd >= 0)
        close(dfd);
    if (!got) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    CRY_CONF_NAME " cannot be read: %s.", g_strerror(err));
        return NULL;
    }

    Reader r = {raw, raw + len, true};
    const char *header = read_string(&r);
    bool old = g_str_equal(header, OUTER_HEADER_OLD);
    if (!old && !g_str_equal(header, OUTER_HEADER))
        r.ok = false;
    uint64_t kdf_len = old ? 0 : read_uint(&r, 8);
    c->n = read_uint(&r, 8);
    c->r = (uint32_t)read_uint(&r, 4);
    c->p = (uint32_t)read_uint(&r, 4);
    c->salt_len = old ? read_uint(&r, 8) : kdf_len - 16;
    if (!r.ok || c->salt_len > sizeof c->salt ||
        (size_t)(r.end - r.p) < c->salt_len) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            CRY_CONF_NAME " is damaged or was made by an "
                            "unknown version of CryFS.");
        return NULL;
    }
    memcpy(c->salt, r.p, c->salt_len);
    r.p += c->salt_len;

    if (secret->key) {
        if (secret->key_len != CRY_DERIVED_KEY) {
            g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                                "The saved key does not fit this vault.");
            return NULL;
        }
        memcpy(c->derived, secret->key, CRY_DERIVED_KEY);
    } else if (!kdf_scrypt(secret->password, strlen(secret->password), c->salt,
                           c->salt_len, c->n, c->r, c->p, c->derived,
                           CRY_DERIVED_KEY, error)) {
        return NULL;
    }

    size_t inner_len = 0, inner_alloc = 0;
    Sealer *s = sealer_new(SEAL_AES_GCM, NULL, c->derived, CRY_OUTER_KEY, 16);
    uint8_t *inner = open_padded(s, r.p, (size_t)(r.end - r.p), &inner_len,
                                 &inner_alloc);
    sealer_free(s);
    if (!inner) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                            secret->key ? "The saved key no longer opens this "
                                          "vault."
                                        : "Wrong password.");
        return NULL;
    }
    Reader ir = {inner, inner + inner_len, true};
    bool ok = g_str_equal(read_string(&ir), INNER_HEADER);
    const char *cipher = read_string(&ir);
    ok = ok && ir.ok;
    if (ok && !(c->cipher = cry_cipher_find(cipher))) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                    "This volume uses the cipher \"%s\", which TuxFS does not "
                    "know.", cipher);
        ok = false;
    } else if (!ok) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            CRY_CONF_NAME " is damaged.");
    }
    if (ok) {
        size_t json_len = 0, json_alloc = 0;
        s = sealer_new(c->cipher->kind, c->cipher->bc,
                       c->derived + CRY_OUTER_KEY, c->cipher->key_len,
                       c->cipher->iv_len);
        uint8_t *json = open_padded(s, ir.p, (size_t)(ir.end - ir.p),
                                    &json_len, &json_alloc);
        sealer_free(s);
        ok = json && parse_json(c, (char *)json, json_len, cipher, error);
        if (!json)
            g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                                CRY_CONF_NAME " is damaged.");
        secret_free(json, json_alloc);
    }
    secret_free(inner, inner_alloc);
    return ok ? g_steal_pointer(&c) : NULL;
}

/* ---- writing ------------------------------------------------------------------ */

/* Appends seal(pad(data)) to out. */
static void append_sealed(GByteArray *out, Sealer *s, const void *data,
                          size_t len, size_t padded)
{
    uint8_t *buf = secret_new(padded);
    uint32_t n = GUINT32_TO_LE((uint32_t)len);
    g_assert(len + 4 < padded);
    memcpy(buf, &n, 4);
    memcpy(buf + 4, data, len);
    random_bytes(buf + 4 + len, padded - 4 - len);
    guint at = out->len;
    g_byte_array_set_size(out, at + (guint)(padded + sealer_overhead(s)));
    sealer_seal(s, NULL, 0, buf, padded, out->data + at);
    secret_free(buf, padded);
}

static void append_string(GByteArray *out, const char *s)
{
    g_byte_array_append(out, (const guint8 *)s, (guint)strlen(s) + 1);
}

static void append_uint(GByteArray *out, uint64_t v, guint n)
{
    v = GUINT64_TO_LE(v);
    g_byte_array_append(out, (guint8 *)&v, n);
}

bool cry_config_save(const CryConfig *c, const char *dir, GError **error)
{
    g_autofree char *root = hex_encode(c->root.b, 16, true);
    g_autofree char *fs_id = hex_encode(c->fs_id, 16, true);
    char *key = hex_encode(c->key, c->cipher->key_len, true);
    char client[64] = "";
    if (c->exclusive)
        g_snprintf(client, sizeof client,
                   "        \"exclusiveClientId\": \"%u\",\n",
                   c->exclusive_client);
    /* Same layout as CryFS writes, everything a string included. */
    char json[INNER_PAD];
    int n = g_snprintf(
        json, sizeof json,
        "{\n    \"cryfs\": {\n        \"rootblob\": \"%s\",\n"
        "        \"key\": \"%s\",\n        \"cipher\": \"%s\",\n"
        "        \"version\": \"%s\",\n        \"createdWithVersion\": \"%s\",\n"
        "        \"lastOpenedWithVersion\": \"%s\",\n"
        "        \"blocksizeBytes\": \"%" G_GUINT64_FORMAT "\",\n"
        "        \"filesystemId\": \"%s\",\n%s        \"migrations\": {\n"
        "            \"hasVersionNumbers\": \"true\",\n"
        "            \"hasParentPointers\": \"true\"\n        }\n    }\n}\n",
        root, key, c->cipher->name, c->version, c->created_with,
        c->last_opened_with, c->block_size, fs_id, client);
    wipe(key, strlen(key));
    g_free(key);
    bool ok = n > 0 && n < INNER_PAD - 4;
    if (!ok)
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_FAILED,
                            CRY_CONF_NAME " would be too long.");
    if (ok) {
        g_autoptr(GByteArray) inner = g_byte_array_new();
        g_autoptr(GByteArray) outer = g_byte_array_new();
        append_string(inner, INNER_HEADER);
        append_string(inner, c->cipher->name);
        Sealer *s = sealer_new(c->cipher->kind, c->cipher->bc,
                               c->derived + CRY_OUTER_KEY, c->cipher->key_len,
                               c->cipher->iv_len);
        append_sealed(inner, s, json, (size_t)n, INNER_PAD);
        sealer_free(s);

        append_string(outer, OUTER_HEADER);
        append_uint(outer, 16 + c->salt_len, 8);
        append_uint(outer, c->n, 8);
        append_uint(outer, c->r, 4);
        append_uint(outer, c->p, 4);
        g_byte_array_append(outer, c->salt, (guint)c->salt_len);
        s = sealer_new(SEAL_AES_GCM, NULL, c->derived, CRY_OUTER_KEY, 16);
        append_sealed(outer, s, inner->data, inner->len, OUTER_PAD);
        sealer_free(s);

        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd < 0) {
            g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                        "The folder cannot be opened: %s.", g_strerror(errno));
            ok = false;
        } else {
            ok = write_file_atomic(dfd, CRY_CONF_NAME, outer->data, outer->len,
                                   0644, error);
            close(dfd);
        }
    }
    wipe(json, sizeof json);
    return ok;
}
