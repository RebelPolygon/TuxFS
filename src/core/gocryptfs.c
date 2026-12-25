/* TuxFS - gocryptfs volumes (on-disk format 2, forward mode).
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Written after the format of gocryptfs (MIT, github.com/rfjakob/gocryptfs):
 *
 *   gocryptfs.conf      JSON: master key sealed with an scrypt-derived key
 *   gocryptfs.diriv     one per directory: 16-byte IV for the names in it
 *   <base64url>         name = EME(diriv, PKCS#7(name))
 *   gocryptfs.longname.<sha256>       item whose encrypted name is too long,
 *   gocryptfs.longname.<sha256>.name  and that encrypted name
 *   file content        18-byte header (version, random file id), then blocks
 *                       of iv | up to 4096 bytes | tag, bound to file id and
 *                       block number; an all-zero block is a hole */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <string.h>
#include <sys/statfs.h>
#include <unistd.h>

#include "backend.h"
#include "json.h"

#define CONF_NAME       "gocryptfs.conf"
#define DIRIV_NAME      "gocryptfs.diriv"
#define LONG_PREFIX     "gocryptfs.longname."
#define LONG_SUFFIX     ".name"
#define KEY_LEN         32
#define HEADER_LEN      18
#define PLAIN_BS        4096
#define IO_BLOCKS       32              /* 128 KiB of plaintext per syscall */
#define MAX_OVERHEAD    40
#define DEFAULT_LOG_N   16

enum {
    F_PLAINTEXT_NAMES = 1 << 0,
    F_DIR_IV          = 1 << 1,
    F_EME_NAMES       = 1 << 2,
    F_GCM_IV128       = 1 << 3,
    F_LONG_NAMES      = 1 << 4,
    F_LONG_NAME_MAX   = 1 << 5,
    F_AES_SIV         = 1 << 6,
    F_RAW64           = 1 << 7,
    F_HKDF            = 1 << 8,
    F_FIDO2           = 1 << 9,
    F_XCHACHA         = 1 << 10,
};
static const char *const flag_names[] = {
    "PlaintextNames", "DirIV", "EMENames", "GCMIV128", "LongNames",
    "LongNameMax", "AESSIV", "Raw64", "HKDF", "FIDO2", "XChaCha20Poly1305"};

typedef struct {
    char    *creator;
    unsigned flags;
    int      long_name_max;     /* 0 = 255 */
    uint8_t *enc_key;
    size_t   enc_key_len;
    uint8_t *salt;
    size_t   salt_len;
    uint64_t n;
    uint32_t r, p;
} Conf;

#define DIR_CACHE_SIZE  32
#define DIR_CACHE_TTL   (G_USEC_PER_SEC)

typedef struct {
    char   *path;
    int     fd;
    uint8_t iv[16];
    gint64  expires;
} CachedDir;

typedef struct {
    Vault    base;
    int      root;
    unsigned flags;
    int      long_name_max;
    bool     prealloc;
    size_t   cipher_bs;
    Sealer  *content;
    Eme     *names;

    GMutex    dir_lock;
    CachedDir dirs[DIR_CACHE_SIZE];
    unsigned  dir_next;
    unsigned  dir_moving;       /* renames going on; the cache rests meanwhile */
    unsigned  dir_changes;      /* renames so far */
    /* Held by writers while a directory exists without its IV file. */
    GRWLock   diriv_lock;
    /* A long name is a file of its own next to the item. This one is held while a pair
     * comes, goes or moves. */
    GMutex    long_lock;

    GMutex      open_lock;
    GHashTable *open_nodes;     /* Node* set, keyed by device and inode */
} Gc;

/* State shared by all handles on one backing file. */
typedef struct {
    dev_t   dev;
    ino_t   ino;
    guint   refs;
    GRWLock content;
    GMutex  id_lock;
    bool    have_id;
    uint8_t id[16];
} Node;

typedef struct {
    VaultFile base;
    int       fd;
    Node     *node;
    char     *path;             /* as opened, for messages */
} GcFile;

/* ======================================================================== */
/* Config file                                                               */
/* ======================================================================== */

static void conf_free(Conf *c)
{
    if (!c)
        return;
    g_free(c->creator);
    g_free(c->enc_key);
    g_free(c->salt);
    g_free(c);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(Conf, conf_free)

static Conf *conf_load(const char *dir, GError **error)
{
    g_autoptr(Conf) c = g_new0(Conf, 1);
    g_autoptr(Json) js = NULL;
    g_autofree uint8_t *raw = NULL;
    const char *problem = NULL, *s;
    size_t len;
    uint64_t version = 0, n = 0, r = 0, p = 0, key_len = 0, lnm = 0;

    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    bool ok = dfd >= 0 && read_file_at(dfd, CONF_NAME, 1 << 20, &raw, &len);
    int err = errno;
    if (dfd >= 0)
        close(dfd);
    if (!ok) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    CONF_NAME " cannot be read: %s.", g_strerror(err));
        return NULL;
    }
    if (!(js = json_parse((char *)raw, len))) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            CONF_NAME " is damaged: it is not valid JSON.");
        return NULL;
    }

    json_u64(js, "Version", &version);
    if (version != 2) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                    "This gocryptfs volume uses format %" G_GUINT64_FORMAT
                    ", which predates gocryptfs 1.0 and is not supported.",
                    version);
        return NULL;
    }
    c->creator = g_strdup(json_str(js, "Creator") ?: "");
    const Json *flags = json_get(js, "FeatureFlags");
    for (const Json *f = flags ? flags->first : NULL; f; f = f->next) {
        unsigned i;
        for (i = 0; i < G_N_ELEMENTS(flag_names); i++)
            if (f->text && g_str_equal(f->text, flag_names[i]))
                break;
        if (i == G_N_ELEMENTS(flag_names)) {
            g_set_error(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                        "This volume needs the gocryptfs feature \"%s\", which "
                        "TuxFS does not know.", f->text ? f->text : "?");
            return NULL;
        }
        c->flags |= 1u << i;
    }
    if (c->flags & F_FIDO2) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                            "This volume is locked with a FIDO2 security key, "
                            "which TuxFS does not support.");
        return NULL;
    }
    json_u64(js, "LongNameMax", &lnm);
    c->long_name_max = (int)MIN(lnm, 255);

    const Json *kdf = json_get(js, "ScryptObject");
    if ((s = json_str(js, "EncryptedKey")))
        c->enc_key = g_base64_decode(s, &c->enc_key_len);
    if ((s = json_str(kdf, "Salt")))
        c->salt = g_base64_decode(s, &c->salt_len);
    json_u64(kdf, "N", &n);
    json_u64(kdf, "R", &r);
    json_u64(kdf, "P", &p);
    json_u64(kdf, "KeyLen", &key_len);

    unsigned f = c->flags;
    /* The same minimums as gocryptfs, against maliciously weakened files. */
    if (!c->enc_key || c->enc_key_len < KEY_LEN + 28)
        problem = "the master key is missing";
    else if (c->salt_len < 32 || n < 1024 || r < 8 || p < 1 ||
             key_len != KEY_LEN || r > G_MAXUINT32 || p > G_MAXUINT32)
        problem = "the scrypt parameters are out of range";
    else if ((f & F_XCHACHA) && (f & (F_AES_SIV | F_GCM_IV128)))
        problem = "contradictory encryption modes";
    else if ((f & F_XCHACHA) && !(f & F_HKDF))
        problem = "XChaCha20-Poly1305 without HKDF";
    else if (!(f & F_XCHACHA) && !(f & F_GCM_IV128))
        problem = "96-bit IVs are not allowed";
    else if ((f & F_PLAINTEXT_NAMES) &&
             (f & (F_EME_NAMES | F_DIR_IV | F_LONG_NAMES | F_RAW64 |
                   F_LONG_NAME_MAX)))
        problem = "contradictory file name modes";
    else if (!(f & F_PLAINTEXT_NAMES) && !(f & F_EME_NAMES))
        problem = "file names use an encryption that is no longer supported";
    else if (!lnm != !(f & F_LONG_NAME_MAX) || lnm > 255)
        problem = "the name length limit is inconsistent";
    if (problem) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    CONF_NAME " is not valid: %s.", problem);
        return NULL;
    }
    c->n = n;
    c->r = (uint32_t)r;
    c->p = (uint32_t)p;
    return g_steal_pointer(&c);
}

static bool conf_save(const char *dir, const Conf *c, GError **error)
{
    g_autoptr(GString) s = g_string_new("{\n\t\"Creator\": ");
    g_autofree char *key = g_base64_encode(c->enc_key, c->enc_key_len);
    g_autofree char *salt = g_base64_encode(c->salt, c->salt_len);
    json_append_string(s, c->creator);
    g_string_append_printf(
        s,
        ",\n\t\"EncryptedKey\": \"%s\",\n\t\"ScryptObject\": {\n"
        "\t\t\"Salt\": \"%s\",\n\t\t\"N\": %" G_GUINT64_FORMAT ",\n"
        "\t\t\"R\": %u,\n\t\t\"P\": %u,\n\t\t\"KeyLen\": %d\n\t},\n"
        "\t\"Version\": 2,\n\t\"FeatureFlags\": [\n",
        key, salt, c->n, c->r, c->p, KEY_LEN);
    const char *sep = "";
    for (unsigned i = 0; i < G_N_ELEMENTS(flag_names); i++)
        if (c->flags & (1u << i)) {
            g_string_append_printf(s, "%s\t\t\"%s\"", sep, flag_names[i]);
            sep = ",\n";
        }
    g_string_append(s, "\n\t]");
    if (c->flags & F_LONG_NAME_MAX)
        g_string_append_printf(s, ",\n\t\"LongNameMax\": %d", c->long_name_max);
    g_string_append(s, "\n}\n");

    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "The folder cannot be opened: %s.", g_strerror(errno));
        return false;
    }
    bool ok = write_file_atomic(dfd, CONF_NAME, s->str, s->len, 0400, error);
    close(dfd);
    return ok;
}

/* The master key is sealed like a content block, always with AES-GCM. */
static Sealer *key_sealer(const Conf *c, const uint8_t *kek)
{
    bool hkdf = c->flags & F_HKDF;
    uint8_t *k = secret_new(KEY_LEN);
    if (hkdf)
        hkdf_sha256(kek, KEY_LEN, "AES-GCM file content encryption", k,
                    KEY_LEN);
    else
        memcpy(k, kek, KEY_LEN);
    Sealer *s = sealer_new(SEAL_AES_GCM, NULL, k, KEY_LEN, hkdf ? 16 : 12);
    secret_free(k, KEY_LEN);
    return s;
}

static const uint8_t block0_aad[8];

/* master and kek are secret_new(KEY_LEN) buffers filled on success. */
static bool conf_unlock(const Conf *c, const VaultSecret *secret,
                        uint8_t *master, uint8_t *kek, GError **error)
{
    if (secret->key) {
        if (secret->key_len != KEY_LEN) {
            g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                                "The saved key does not fit this vault.");
            return false;
        }
        memcpy(kek, secret->key, KEY_LEN);
    } else if (!kdf_scrypt(secret->password, strlen(secret->password), c->salt,
                           c->salt_len, c->n, c->r, c->p, kek, KEY_LEN,
                           error)) {
        return false;
    }
    Sealer *s = key_sealer(c, kek);
    bool ok = c->enc_key_len == KEY_LEN + sealer_overhead(s) &&
              sealer_open(s, block0_aad, sizeof block0_aad, c->enc_key,
                          c->enc_key_len, master);
    sealer_free(s);
    if (!ok)
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                            secret->key ? "The saved key no longer opens this "
                                          "vault."
                                        : "Wrong password.");
    return ok;
}

static bool conf_set_password(Conf *c, const uint8_t *master,
                              const char *password, VaultKey *key,
                              GError **error)
{
    uint8_t *kek = secret_new(KEY_LEN);
    g_free(c->salt);
    c->salt_len = 32;
    c->salt = g_malloc(c->salt_len);
    random_bytes(c->salt, c->salt_len);
    c->r = 8;
    c->p = 1;
    bool ok = kdf_scrypt(password, strlen(password), c->salt, c->salt_len, c->n,
                         c->r, c->p, kek, KEY_LEN, error);
    if (ok) {
        Sealer *s = key_sealer(c, kek);
        g_free(c->enc_key);
        c->enc_key_len = KEY_LEN + sealer_overhead(s);
        c->enc_key = g_malloc(c->enc_key_len);
        sealer_seal(s, block0_aad, sizeof block0_aad, master, KEY_LEN,
                    c->enc_key);
        sealer_free(s);
        if (key) {
            memcpy(key->data, kek, KEY_LEN);
            key->len = KEY_LEN;
        }
    }
    secret_free(kek, KEY_LEN);
    return ok;
}

/* ======================================================================== */
/* File names                                                                */
/* ======================================================================== */

static bool name_ok(const char *name)
{
    size_t n = strlen(name);
    return n > 0 && n <= 255 && !strchr(name, '/') &&
           strcmp(name, ".") && strcmp(name, "..");
}

typedef struct {
    char  name[256];    /* what the item is called in the backing directory */
    char *full;         /* the whole encrypted name if `name` is its hash */
} CName;

static void cname_clear(CName *c)
{
    g_free(c->full);
    c->full = NULL;
}
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(CName, cname_clear)

static int name_encrypt(Gc *g, const char *name, const uint8_t iv[16],
                        CName *out)
{
    uint8_t buf[272];
    size_t n = strlen(name);
    out->full = NULL;
    if (n > 255)
        return -ENAMETOOLONG;
    if (!name_ok(name))
        return -EINVAL;
    if (g->flags & F_PLAINTEXT_NAMES) {
        strcpy(out->name, name);
        return 0;
    }
    size_t pad = 16 - n % 16;
    memcpy(buf, name, n);
    memset(buf + n, (int)pad, pad);
    eme_transform(g->names, true, iv, buf, n + pad);
    bool padded = !(g->flags & F_RAW64);
    char *enc = b64url_encode(buf, n + pad, padded);
    size_t len = strlen(enc);
    if (len <= 255 &&
        !((g->flags & F_LONG_NAMES) && len > (size_t)g->long_name_max)) {
        strcpy(out->name, enc);
        g_free(enc);
        return 0;
    }
    if (!(g->flags & F_LONG_NAMES)) {
        g_free(enc);
        return -ENAMETOOLONG;
    }
    uint8_t hash[32];
    SHA256((uint8_t *)enc, len, hash);
    g_autofree char *h = b64url_encode(hash, sizeof hash, padded);
    g_snprintf(out->name, sizeof out->name, LONG_PREFIX "%s", h);
    out->full = enc;
    return 0;
}

static char *name_decrypt(Gc *g, const char *cname, const uint8_t iv[16])
{
    size_t n;
    uint8_t *b =
        b64url_decode(cname, strlen(cname), !(g->flags & F_RAW64), &n);
    if (!b || n == 0 || n % 16 || n > 256)
        goto bad;
    eme_transform(g->names, false, iv, b, n);
    uint8_t pad = b[n - 1];
    if (pad == 0 || pad > 16 || pad >= n)
        goto bad;
    for (size_t i = n - pad; i < n; i++)
        if (b[i] != pad)
            goto bad;
    n -= pad;
    if (memchr(b, 0, n))
        goto bad;
    b[n] = 0;
    if (!name_ok((char *)b))
        goto bad;
    return (char *)b;
bad:
    g_free(b);
    return NULL;
}

/* The config file, its backup and its temporary copy. They sit in the root next
 * to the user's files, which matters when names are not encrypted. */
static bool is_conf_file(const char *cname)
{
    return g_str_equal(cname, CONF_NAME) ||
           g_str_equal(cname, CONF_NAME ".bak") ||
           g_str_equal(cname, CONF_NAME ".tmp");
}

static bool is_long_content(const char *cname)
{
    return g_str_has_prefix(cname, LONG_PREFIX) &&
           !g_str_has_suffix(cname, LONG_SUFFIX);
}

static bool item_exists(int dirfd, const char *cname)
{
    struct stat st;
    return !fstatat(dirfd, cname, &st, AT_SYMLINK_NOFOLLOW);
}

/* With long_lock held, before the item is made. Nothing to do for a short name, or one
 * that is in use already. *wrote: long_name_drop() has to undo it if there will be no
 * item after all. */
static int long_name_write(int dirfd, const CName *c, bool *wrote)
{
    char file[272];
    const int flags = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC;
    *wrote = false;
    if (!c->full)
        return 0;
    g_snprintf(file, sizeof file, "%s" LONG_SUFFIX, c->name);
    int fd = openat(dirfd, file, flags, 0444);
    if (fd < 0 && errno == EEXIST) {
        if (item_exists(dirfd, c->name))
            return 0;
        /* Left behind by somebody who was interrupted, and maybe incomplete. */
        unlinkat(dirfd, file, 0);
        fd = openat(dirfd, file, flags, 0444);
    }
    if (fd < 0)
        return -errno;
    int r = pwrite_full(fd, c->full, strlen(c->full), 0);
    if (close(fd) && !r)
        r = -errno;
    if (r)
        unlinkat(dirfd, file, 0);
    *wrote = !r;
    return r;
}

/* With long_lock held, after the item is gone. It may still be there: renaming one hard
 * link to another does nothing. */
static void long_name_drop(int dirfd, const char *cname)
{
    char file[272];
    if (!is_long_content(cname) || item_exists(dirfd, cname))
        return;
    g_snprintf(file, sizeof file, "%s" LONG_SUFFIX, cname);
    unlinkat(dirfd, file, 0);
}

static void long_lock(Gc *g, const CName *c)
{
    if (c->full)
        g_mutex_lock(&g->long_lock);
}

static void long_unlock(Gc *g, const CName *c)
{
    if (c->full)
        g_mutex_unlock(&g->long_lock);
}

/* ======================================================================== */
/* Directories                                                               */
/* ======================================================================== */

static int diriv_read(Gc *g, int dirfd, uint8_t iv[16])
{
    static const uint8_t zero[16];
    uint8_t buf[17];
    memset(iv, 0, 16);
    if (!(g->flags & F_DIR_IV))
        return 0;
    int fd = open_regular(dirfd, DIRIV_NAME);
    if (fd < 0)
        return fd == -ENOENT ? -EIO : fd;
    ssize_t n = pread_full(fd, buf, sizeof buf, 0);
    close(fd);
    if (n != 16 || !memcmp(buf, zero, 16))
        return n < 0 ? (int)n : -EIO;
    memcpy(iv, buf, 16);
    return 0;
}

static int diriv_create(int dirfd)
{
    uint8_t iv[16];
    random_bytes(iv, sizeof iv);
    int fd = openat(dirfd, DIRIV_NAME, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                    0444);
    if (fd < 0)
        return -errno;
    int r = pwrite_full(fd, iv, sizeof iv, 0);
    if (!r && fsync(fd) && errno != EINVAL && errno != EOPNOTSUPP)
        r = -errno;
    if (close(fd) && !r)
        r = -errno;
    if (r)
        unlinkat(dirfd, DIRIV_NAME, 0);
    return r;
}

static void dir_cache_clear(Gc *g)
{
    for (int i = 0; i < DIR_CACHE_SIZE; i++) {
        CachedDir *d = &g->dirs[i];
        if (d->path) {
            close(d->fd);
            g_clear_pointer(&d->path, g_free);
        }
    }
}

/* Around everything that can take a directory's path away. A lookup that began
 * before must not leave the old directory in the cache under a path that belongs
 * to another one now. */
static void dir_moving_begin(Gc *g)
{
    g_mutex_lock(&g->dir_lock);
    g->dir_moving++;
    dir_cache_clear(g);
    g_mutex_unlock(&g->dir_lock);
}

static void dir_moving_end(Gc *g)
{
    g_mutex_lock(&g->dir_lock);
    g->dir_moving--;
    g->dir_changes++;
    g_mutex_unlock(&g->dir_lock);
}

/* Opens (O_PATH) the backing directory of a plaintext directory and reads the
 * IV for names inside it. Walks down one level at a time without following
 * symlinks, so a tampered vault cannot lead out of its folder. */
static int dir_open(Gc *g, const char *path, uint8_t iv[16])
{
    gint64 now = g_get_monotonic_time();
    int fd = -1, r;

    g_mutex_lock(&g->dir_lock);
    unsigned changes = g->dir_changes;
    for (int i = 0; i < DIR_CACHE_SIZE && fd < 0 && !g->dir_moving; i++) {
        CachedDir *d = &g->dirs[i];
        if (d->path && d->expires > now && g_str_equal(d->path, path)) {
            fd = fcntl(d->fd, F_DUPFD_CLOEXEC, 3);
            memcpy(iv, d->iv, 16);
        }
    }
    g_mutex_unlock(&g->dir_lock);
    if (fd >= 0)
        return fd;

    if (!path[1]) {
        fd = fcntl(g->root, F_DUPFD_CLOEXEC, 3);
        if (fd < 0)
            return -errno;
        r = diriv_read(g, fd, iv);
    } else {
        g_autofree char *parent = vault_path_parent(path);
        g_auto(CName) c = {0};
        int pfd = dir_open(g, parent, iv);
        if (pfd < 0)
            return pfd;
        r = name_encrypt(g, vault_path_name(path), iv, &c);
        if (!r) {
            g_rw_lock_reader_lock(&g->diriv_lock);
            fd = openat(pfd, c.name,
                        O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            r = fd < 0 ? -errno : diriv_read(g, fd, iv);
            g_rw_lock_reader_unlock(&g->diriv_lock);
        }
        close(pfd);
        if (fd < 0)
            return r;
    }
    if (r) {
        if (r == -EIO)
            vault_report_damage(&g->base, "%s: the folder's " DIRIV_NAME
                                " is missing or damaged", path);
        close(fd);
        return r;
    }

    g_mutex_lock(&g->dir_lock);
    bool current = !g->dir_moving && g->dir_changes == changes;
    int keep = current ? fcntl(fd, F_DUPFD_CLOEXEC, 3) : -1;
    if (keep >= 0) {
        CachedDir *d = &g->dirs[g->dir_next++ % DIR_CACHE_SIZE];
        if (d->path) {
            close(d->fd);
            g_free(d->path);
        }
        d->path = g_strdup(path);
        d->fd = keep;
        memcpy(d->iv, iv, 16);
        d->expires = now + DIR_CACHE_TTL;
    }
    g_mutex_unlock(&g->dir_lock);
    return fd;
}

/* Backing directory and name of an item. For "/" that is the root and ".". */
static int locate(Gc *g, const char *path, CName *c)
{
    uint8_t iv[16];
    c->full = NULL;
    if (!path[1]) {
        strcpy(c->name, ".");
        int fd = fcntl(g->root, F_DUPFD_CLOEXEC, 3);
        return fd < 0 ? -errno : fd;
    }
    const char *name = vault_path_name(path);
    if ((g->flags & F_PLAINTEXT_NAMES) && name == path + 1 &&
        is_conf_file(name))
        return -EPERM;
    g_autofree char *parent = vault_path_parent(path);
    int fd = dir_open(g, parent, iv);
    if (fd < 0)
        return fd;
    int r = name_encrypt(g, name, iv, c);
    if (r) {
        close(fd);
        return r;
    }
    return fd;
}

/* ======================================================================== */
/* Sizes and links                                                           */
/* ======================================================================== */

static uint64_t plain_size(const Gc *g, uint64_t csize)
{
    uint64_t over = g->cipher_bs - PLAIN_BS;
    if (csize <= HEADER_LEN)
        return 0;
    uint64_t body = csize - HEADER_LEN, tail = body % g->cipher_bs;
    uint64_t size = body / g->cipher_bs * PLAIN_BS;
    if (tail)       /* a torn last block still counts as one byte */
        size += tail > over ? tail - over : 1;
    return size;
}

static uint64_t cipher_size(const Gc *g, uint64_t size)
{
    if (!size)
        return 0;
    uint64_t blocks = (size - 1) / PLAIN_BS + 1;
    return HEADER_LEN + size + blocks * (g->cipher_bs - PLAIN_BS);
}

static int link_target(Gc *g, int dirfd, const char *cname, char **out)
{
    char buf[PATH_MAX * 2];
    ssize_t n = readlinkat(dirfd, cname, buf, sizeof buf - 1);
    if (n < 0)
        return -errno;
    buf[n] = 0;
    if ((g->flags & F_PLAINTEXT_NAMES) || !n) {
        *out = g_strdup(buf);
        return 0;
    }
    size_t clen, over = sealer_overhead(g->content);
    uint8_t *c = b64url_decode(buf, (size_t)n, !(g->flags & F_RAW64), &clen);
    char *plain = c && clen > over ? g_malloc0(clen - over + 1) : NULL;
    if (!plain || !sealer_open(g->content, block0_aad, sizeof block0_aad, c,
                               clen, (uint8_t *)plain)) {
        g_free(c);
        g_free(plain);
        return -EIO;
    }
    g_free(c);
    *out = plain;
    return 0;
}

static void stat_translate(Gc *g, int dirfd, const char *cname,
                           struct stat *st)
{
    if (S_ISREG(st->st_mode)) {
        st->st_size = (off_t)plain_size(g, (uint64_t)st->st_size);
    } else if (S_ISLNK(st->st_mode)) {
        g_autofree char *t = NULL;
        st->st_size = link_target(g, dirfd, cname, &t) ? 0 : (off_t)strlen(t);
    }
}

static int gc_stat(Vault *v, const char *path, struct stat *st)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    int r = fstatat(fd, c.name, st, AT_SYMLINK_NOFOLLOW) ? -errno : 0;
    if (!r)
        stat_translate(g, fd, c.name, st);
    close(fd);
    return r;
}

static int gc_list(Vault *v, const char *path, bool stats, GPtrArray *out)
{
    Gc *g = (Gc *)v;
    uint8_t iv[16];
    int pfd = dir_open(g, path, iv);
    if (pfd < 0)
        return pfd;
    int fd = openat(pfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    close(pfd);
    DIR *d = fd < 0 ? NULL : fdopendir(fd);
    if (!d) {
        int r = -errno;
        if (fd >= 0)
            close(fd);
        return r;
    }
    bool encrypted = !(g->flags & F_PLAINTEXT_NAMES), root = !path[1];
    int r = 0;
    for (;;) {
        errno = 0;
        struct dirent *de = readdir(d);
        if (!de) {
            r = -errno;
            break;
        }
        const char *cn = de->d_name;
        char *name;
        if (g_str_equal(cn, ".") || g_str_equal(cn, ".."))
            continue;
        if (root && is_conf_file(cn))
            continue;
        if (!encrypted) {
            name = g_strdup(cn);
        } else if (g_str_has_prefix(cn, DIRIV_NAME)) {
            continue;
        } else if (g_str_has_prefix(cn, LONG_PREFIX)) {
            if (!is_long_content(cn))
                continue;
            char file[272];
            uint8_t *full;
            size_t len;
            g_snprintf(file, sizeof file, "%s" LONG_SUFFIX, cn);
            name = NULL;
            if (read_file_at(fd, file, 344, &full, &len)) {
                name = name_decrypt(g, (char *)full, iv);
                g_free(full);
            }
        } else {
            name = name_decrypt(g, cn, iv);
        }
        if (!name) {
            vault_report_damage(v, "%s: the name of \"%s\" cannot be decrypted",
                                path, cn);
            continue;
        }
        VaultEntry *e = g_new0(VaultEntry, 1);
        e->name = name;
        e->st.st_ino = de->d_ino;
        e->st.st_mode = DTTOIF(de->d_type);
        if (stats || de->d_type == DT_UNKNOWN) {
            if (fstatat(fd, cn, &e->st, AT_SYMLINK_NOFOLLOW)) {
                vault_entry_free(e);    /* vanished in the meantime */
                continue;
            }
            stat_translate(g, fd, cn, &e->st);
        }
        g_ptr_array_add(out, e);
    }
    closedir(d);
    return r;
}

/* ======================================================================== */
/* Creating, removing, renaming                                              */
/* ======================================================================== */

static int gc_mkdir(Vault *v, const char *path, mode_t mode)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    if (!path[1])
        return -EEXIST;
    bool wrote_name;
    int fd = locate(g, path, &c), r;
    if (fd < 0)
        return fd;
    long_lock(g, &c);
    if ((r = long_name_write(fd, &c, &wrote_name))) {
        /* No space, probably. */
    } else if (g->flags & F_DIR_IV) {
        g_rw_lock_writer_lock(&g->diriv_lock);
        /* We must be able to enter the directory to add its IV. */
        if (mkdirat(fd, c.name, mode | 0700)) {
            r = -errno;
        } else {
            int sub = openat(fd, c.name,
                             O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            r = sub < 0 ? -errno : diriv_create(sub);
            if (!r && (mode & 0700) != 0700) {
                struct stat st;
                if (!fstat(sub, &st))
                    fchmod(sub, (st.st_mode & 07077) | (mode & 0700));
            }
            if (sub >= 0)
                close(sub);
            if (r)
                unlinkat(fd, c.name, AT_REMOVEDIR);
        }
        g_rw_lock_writer_unlock(&g->diriv_lock);
    } else if (mkdirat(fd, c.name, mode)) {
        r = -errno;
    }
    if (r && wrote_name)
        long_name_drop(fd, c.name);
    long_unlock(g, &c);
    close(fd);
    return r;
}

/* chmod() for a descriptor of any kind, so that no link can come in between. */
static int chmod_fd(int fd, mode_t mode)
{
    char path[32];
    g_snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    return chmod(path, mode & 07777) ? -errno : 0;
}

/* Takes out a directory's IV file and removes it. */
static int rmdir_with_iv(Gc *g, int fd, const char *cname)
{
    int sub = openat(fd, cname, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (sub < 0)
        return -errno;
    int r = 0, others = 0;
    bool have_iv = false;
    DIR *d = fdopendir(fcntl(sub, F_DUPFD_CLOEXEC, 3));
    if (!d) {
        r = -errno;
        close(sub);
        return r;
    }
    for (struct dirent *de; (de = readdir(d));) {
        if (g_str_equal(de->d_name, DIRIV_NAME))
            have_iv = true;
        else if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
            others++;
    }
    closedir(d);
    if (others) {
        close(sub);
        return -ENOTEMPTY;
    }
    /* The IV file has to go before the directory can. Park it next door so it
     * can be put back if somebody adds a file at this very moment. */
    char parked[64];
    g_snprintf(parked, sizeof parked, DIRIV_NAME ".rmdir.%u%u", g_random_int(),
               g_random_int());
    g_rw_lock_writer_lock(&g->diriv_lock);
    if (have_iv && renameat(sub, DIRIV_NAME, fd, parked)) {
        r = -errno;
    } else if (unlinkat(fd, cname, AT_REMOVEDIR)) {
        r = -errno;
        if (have_iv)
            renameat(fd, parked, sub, DIRIV_NAME);
    } else if (have_iv) {
        unlinkat(fd, parked, 0);
    }
    g_rw_lock_writer_unlock(&g->diriv_lock);
    close(sub);
    return r;
}

/* Between dir_moving_begin() and dir_moving_end(), with long_lock for a long name. */
static int rmdir_at(Gc *g, int fd, const char *cname)
{
    int r = 0;
    if (g->flags & F_DIR_IV) {
        /* A directory can be removed whatever its own permissions are, but to take
         * out the IV file we need them. */
        struct stat st;
        int dir = openat(fd, cname, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dir < 0)
            return -errno;
        bool lent = !fstat(dir, &st) && (st.st_mode & 0700) != 0700 &&
                    !chmod_fd(dir, st.st_mode | 0700);
        r = rmdir_with_iv(g, fd, cname);
        if (r && lent)
            chmod_fd(dir, st.st_mode);
        close(dir);
    } else if (unlinkat(fd, cname, AT_REMOVEDIR)) {
        r = -errno;
    }
    if (!r)
        long_name_drop(fd, cname);
    return r;
}

static int gc_rmdir(Vault *v, const char *path)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    long_lock(g, &c);
    dir_moving_begin(g);
    int r = rmdir_at(g, fd, c.name);
    dir_moving_end(g);
    long_unlock(g, &c);
    close(fd);
    return r;
}

static int gc_unlink(Vault *v, const char *path)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    long_lock(g, &c);
    int r = unlinkat(fd, c.name, 0) ? -errno : 0;
    if (!r)
        long_name_drop(fd, c.name);
    long_unlock(g, &c);
    close(fd);
    return r;
}

static int gc_rename(Vault *v, const char *from, const char *to,
                     unsigned flags)
{
    Gc *g = (Gc *)v;
    g_auto(CName) a = {0}, b = {0};
    bool wrote_name = false;
    if (flags & ~(unsigned)(RENAME_NOREPLACE | RENAME_EXCHANGE))
        return -EINVAL;
    int fa = locate(g, from, &a);
    if (fa < 0)
        return fa;
    int fb = locate(g, to, &b), r = 0;
    if (fb < 0) {
        close(fa);
        return fb;
    }
    bool any_long = a.full || b.full;
    if (any_long)
        g_mutex_lock(&g->long_lock);
    if ((r = long_name_write(fb, &b, &wrote_name)))
        goto out;
    dir_moving_begin(g);
    r = renameat2(fa, a.name, fb, b.name, flags) ? -errno : 0;
    if ((r == -ENOTEMPTY || r == -EEXIST) && !flags) {
        /* An "empty" directory still holds its IV file. */
        struct stat st;
        if (!fstatat(fa, a.name, &st, AT_SYMLINK_NOFOLLOW) &&
            S_ISDIR(st.st_mode) && !(r = rmdir_at(g, fb, b.name))) {
            r = long_name_write(fb, &b, &wrote_name);   /* went with it */
            if (!r)
                r = renameat(fa, a.name, fb, b.name) ? -errno : 0;
        }
    } else if (r == -EINVAL && flags == RENAME_NOREPLACE) {
        /* The backing filesystem lacks the flag (NFS, some FUSE ones). */
        struct stat st;
        if (!fstatat(fb, b.name, &st, AT_SYMLINK_NOFOLLOW))
            r = -EEXIST;
        else
            r = renameat(fa, a.name, fb, b.name) ? -errno : 0;
    }
    dir_moving_end(g);
    if (r && wrote_name)
        long_name_drop(fb, b.name);
    else if (!r)
        long_name_drop(fa, a.name);
out:
    if (any_long)
        g_mutex_unlock(&g->long_lock);
    close(fa);
    close(fb);
    return r;
}

static int gc_symlink(Vault *v, const char *target, const char *path)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    g_autofree char *enc = NULL;
    int fd = locate(g, path, &c), r = 0;
    if (fd < 0)
        return fd;
    if (!(g->flags & F_PLAINTEXT_NAMES)) {
        size_t n = strlen(target), over = sealer_overhead(g->content);
        g_autofree uint8_t *buf = g_malloc(n + over);
        sealer_seal(g->content, block0_aad, sizeof block0_aad,
                    (const uint8_t *)target, n, buf);
        enc = b64url_encode(buf, n + over, !(g->flags & F_RAW64));
    }
    bool wrote_name;
    long_lock(g, &c);
    r = long_name_write(fd, &c, &wrote_name);
    if (!r && symlinkat(enc ? enc : target, fd, c.name)) {
        r = -errno;
        if (wrote_name)
            long_name_drop(fd, c.name);
    }
    long_unlock(g, &c);
    close(fd);
    return r;
}

static int gc_readlink(Vault *v, const char *path, char **target)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    int r = link_target(g, fd, c.name, target);
    if (r == -EIO)
        vault_report_damage(v, "%s: the link target failed verification", path);
    close(fd);
    return r;
}

static int gc_link(Vault *v, const char *from, const char *to)
{
    Gc *g = (Gc *)v;
    g_auto(CName) a = {0}, b = {0};
    int fa = locate(g, from, &a), r = 0;
    if (fa < 0)
        return fa;
    int fb = locate(g, to, &b);
    if (fb < 0) {
        close(fa);
        return fb;
    }
    bool wrote_name;
    long_lock(g, &b);
    r = long_name_write(fb, &b, &wrote_name);
    if (!r && linkat(fa, a.name, fb, b.name, 0)) {
        r = -errno;
        if (wrote_name)
            long_name_drop(fb, b.name);
    }
    long_unlock(g, &b);
    close(fa);
    close(fb);
    return r;
}

static int gc_chmod(Vault *v, const char *path, mode_t mode)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    struct stat st;
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    int item = openat(fd, c.name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    int r = item < 0 || fstat(item, &st) ? -errno
            : S_ISLNK(st.st_mode)        ? -EOPNOTSUPP
                                         : chmod_fd(item, mode);
    if (item >= 0)
        close(item);
    close(fd);
    return r;
}

static int gc_chown(Vault *v, const char *path, uid_t uid, gid_t gid)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    int r = fchownat(fd, c.name, uid, gid, AT_SYMLINK_NOFOLLOW) ? -errno : 0;
    close(fd);
    return r;
}

static int gc_utimens(Vault *v, const char *path, const struct timespec ts[2])
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    int fd = locate(g, path, &c);
    if (fd < 0)
        return fd;
    int r = utimensat(fd, c.name, ts, AT_SYMLINK_NOFOLLOW) ? -errno : 0;
    close(fd);
    return r;
}

static int gc_statvfs(Vault *v, struct statvfs *st)
{
    return fstatvfs(((Gc *)v)->root, st) ? -errno : 0;
}

static int gc_sync(Vault *v)
{
    return syncfs(((Gc *)v)->root) ? -errno : 0;
}

/* ======================================================================== */
/* File content                                                              */
/* ======================================================================== */

static guint node_hash(gconstpointer p)
{
    const Node *n = p;
    uint64_t h = (uint64_t)n->ino * UINT64_C(0x9e3779b97f4a7c15) ^ n->dev;
    return (guint)(h >> 32);
}

static gboolean node_equal(gconstpointer a, gconstpointer b)
{
    const Node *x = a, *y = b;
    return x->ino == y->ino && x->dev == y->dev;
}

static Node *node_get(Gc *g, const struct stat *st)
{
    Node key = {.dev = st->st_dev, .ino = st->st_ino};
    g_mutex_lock(&g->open_lock);
    Node *n = g_hash_table_lookup(g->open_nodes, &key);
    if (!n) {
        n = g_new0(Node, 1);
        n->dev = st->st_dev;
        n->ino = st->st_ino;
        g_rw_lock_init(&n->content);
        g_mutex_init(&n->id_lock);
        g_hash_table_add(g->open_nodes, n);
    }
    n->refs++;
    g_mutex_unlock(&g->open_lock);
    return n;
}

static void node_free(Node *n)
{
    g_rw_lock_clear(&n->content);
    g_mutex_clear(&n->id_lock);
    g_free(n);
}

static void block_aad(uint8_t aad[24], uint64_t block, const uint8_t id[16])
{
    uint64_t be = GUINT64_TO_BE(block);
    memcpy(aad, &be, 8);
    memcpy(aad + 8, id, 16);
}

/* Per-thread ciphertext buffer; malloc() would mmap one this size each time. */
static uint8_t *io_buffer(void)
{
    static GPrivate priv = G_PRIVATE_INIT(g_free);
    uint8_t *b = g_private_get(&priv);
    if (!b) {
        b = g_malloc(IO_BLOCKS * (PLAIN_BS + MAX_OVERHEAD));
        g_private_set(&priv, b);
    }
    return b;
}

/* 1 = the id is in n->id, 0 = the file has no content, <0 = error. */
static int load_id(GcFile *f)
{
    static const uint8_t zero[16];
    Node *n = f->node;
    uint8_t h[HEADER_LEN + 1];
    int r = 1;
    g_mutex_lock(&n->id_lock);
    if (!n->have_id) {
        /* A lone header counts as empty, as an interrupted write leaves. */
        ssize_t got = pread_full(f->fd, h, sizeof h, 0);
        if (got < 0) {
            r = (int)got;
        } else if ((size_t)got < sizeof h) {
            r = 0;
        } else if (h[0] != 0 || h[1] != 2 || !memcmp(h + 2, zero, 16)) {
            vault_report_damage(f->base.v, "%s: the file header is damaged",
                                f->path);
            r = -EIO;
        } else {
            memcpy(n->id, h + 2, 16);
            n->have_id = true;
        }
    }
    g_mutex_unlock(&n->id_lock);
    return r;
}

static bool all_zero(const uint8_t *p, size_t n)
{
    return !p[0] && !memcmp(p, p + 1, n - 1);
}

/* Decrypts one block of clen bytes; returns its plaintext length or -EIO. */
static ssize_t block_open(GcFile *f, const uint8_t *c, size_t clen,
                          uint64_t block, uint8_t *out)
{
    Gc *g = (Gc *)f->base.v;
    size_t iv_len = sealer_iv_len(g->content);
    uint8_t aad[24];
    if (clen == g->cipher_bs && all_zero(c, clen)) {
        memset(out, 0, PLAIN_BS);
        return PLAIN_BS;
    }
    block_aad(aad, block, f->node->id);
    if (clen < iv_len || all_zero(c, iv_len) ||
        !sealer_open(g->content, aad, sizeof aad, c, clen, out)) {
        vault_report_damage(f->base.v, "%s: block %" G_GUINT64_FORMAT
                            " failed verification", f->path, block);
        return -EIO;
    }
    return (ssize_t)(clen - sealer_overhead(g->content));
}

/* Caller holds node->content. */
static ssize_t content_read(GcFile *f, uint8_t *dst, size_t len, uint64_t off)
{
    Gc *g = (Gc *)f->base.v;
    uint8_t *cbuf = io_buffer(), partial[PLAIN_BS];
    size_t done = 0;
    int have = load_id(f);
    if (have <= 0)
        return have;
    while (done < len) {
        uint64_t first = (off + done) / PLAIN_BS;
        uint64_t last = (off + len - 1) / PLAIN_BS;
        size_t blocks = (size_t)MIN(last - first + 1, IO_BLOCKS);
        ssize_t got = pread_full(f->fd, cbuf, blocks * g->cipher_bs,
                                 (off_t)(HEADER_LEN + first * g->cipher_bs));
        if (got < 0)
            return got;
        for (size_t i = 0; i < blocks; i++) {
            size_t start = i * g->cipher_bs;
            if ((size_t)got <= start)
                return (ssize_t)done;
            size_t clen = MIN((size_t)got - start, g->cipher_bs);
            size_t skip = (off + done) % PLAIN_BS;
            bool direct = !skip && len - done >= PLAIN_BS;
            ssize_t n = block_open(f, cbuf + start, clen, first + i,
                                   direct ? dst + done : partial);
            if (n < 0)
                return n;
            if (!direct) {
                size_t want = MIN(len - done, PLAIN_BS - skip);
                size_t avail = (size_t)n > skip ? (size_t)n - skip : 0;
                size_t take = MIN(want, avail);
                memcpy(dst + done, partial + skip, take);
                wipe(partial, (size_t)n);
                done += take;
            } else {
                done += (size_t)n;
            }
            if (n < PLAIN_BS)
                return (ssize_t)done;
        }
    }
    return (ssize_t)done;
}

/* Reserves space first, so that a full disk cannot leave a torn block. Not every
 * filesystem can do that. */
static int reserve(const Gc *g, int fd, uint64_t off, size_t len)
{
    if (g->prealloc &&
        fallocate(fd, FALLOC_FL_KEEP_SIZE, (off_t)off, (off_t)len) &&
        (errno == ENOSPC || errno == EDQUOT || errno == EFBIG))
        return -errno;
    return 0;
}

/* Caller holds node->content for writing and has dealt with holes. */
static ssize_t content_write(GcFile *f, const uint8_t *src, size_t len,
                             uint64_t off)
{
    Gc *g = (Gc *)f->base.v;
    Node *node = f->node;
    uint8_t *cbuf = io_buffer(), merged[PLAIN_BS], before[PLAIN_BS + MAX_OVERHEAD];
    size_t done = 0;
    bool was_empty = false;
    int r = load_id(f);
    if (r < 0)
        return r;
    if (r == 0) {
        uint8_t h[HEADER_LEN] = {0, 2};
        random_bytes(h + 2, 16);
        if ((r = reserve(g, f->fd, 0, HEADER_LEN)) ||
            (r = pwrite_full(f->fd, h, HEADER_LEN, 0))) {
            if (ftruncate(f->fd, 0))
                r = -errno;
            return r;
        }
        memcpy(node->id, h + 2, 16);
        node->have_id = true;
        was_empty = true;
    }
    r = 0;
    while (done < len) {
        uint64_t first = (off + done) / PLAIN_BS;
        size_t clen = 0, taken = 0, n_before = 0;
        struct stat st;
        for (int i = 0; i < IO_BLOCKS && done + taken < len; i++) {
            uint64_t block = first + (uint64_t)i;
            size_t skip = (off + done + taken) % PLAIN_BS;
            size_t n = MIN(len - done - taken, PLAIN_BS - skip);
            const uint8_t *plain = src + done + taken;
            size_t plen = n;
            uint8_t aad[24];
            if (skip || n < PLAIN_BS) {
                /* Part of a block: merge with what is there. This reads into
                 * the same per-thread buffer, so flush what is in it. */
                if (clen)
                    break;
                ssize_t old = content_read(f, merged, PLAIN_BS,
                                           block * PLAIN_BS);
                if (old < 0) {
                    r = (int)old;
                    goto out;
                }
                if (old) {
                    n_before = (size_t)old + sealer_overhead(g->content);
                    memcpy(before, cbuf, n_before);
                }
                if ((size_t)old < skip)
                    memset(merged + old, 0, skip - (size_t)old);
                memcpy(merged + skip, plain, n);
                plain = merged;
                plen = MAX((size_t)old, skip + n);
            }
            block_aad(aad, block, node->id);
            sealer_seal(g->content, aad, sizeof aad, plain, plen, cbuf + clen);
            clen += plen + sealer_overhead(g->content);
            taken += n;
            if (plain == merged)
                break;
        }
        uint64_t coff = HEADER_LEN + first * g->cipher_bs;
        if (fstat(f->fd, &st))
            r = -errno;
        if (r || (r = reserve(g, f->fd, coff, clen)))
            break;
        if ((r = pwrite_full(f->fd, cbuf, clen, (off_t)coff))) {
            /* The disk is full, or gone. The old block takes no new space. */
            if (n_before)
                pwrite_full(f->fd, before, n_before, (off_t)coff);
            if (ftruncate(f->fd, st.st_size)) {
                /* Then a torn block stays at the end. Nobody can help that. */
            }
            break;
        }
        done += taken;
        was_empty = false;
    }
out:
    wipe(merged, sizeof merged);
    if (r && was_empty && !ftruncate(f->fd, 0))
        node->have_id = false;
    return r && !done ? r : (ssize_t)done;
}

static int current_size(GcFile *f, uint64_t *size)
{
    struct stat st;
    if (fstat(f->fd, &st))
        return -errno;
    *size = plain_size((Gc *)f->base.v, (uint64_t)st.st_size);
    return 0;
}

/* Fills the last block up to its end, as blocks before a hole must be full. */
static int pad_last_block(GcFile *f, uint64_t size)
{
    static const uint8_t zero[PLAIN_BS];
    size_t tail = size % PLAIN_BS;
    if (!tail)
        return 0;
    ssize_t n = content_write(f, zero, PLAIN_BS - tail, size);
    return n < 0 ? (int)n : 0;
}

static ssize_t gc_file_read(VaultFile *vf, void *buf, size_t n, off_t off)
{
    GcFile *f = (GcFile *)vf;
    g_rw_lock_reader_lock(&f->node->content);
    ssize_t r = content_read(f, buf, n, (uint64_t)off);
    g_rw_lock_reader_unlock(&f->node->content);
    return r;
}

static ssize_t gc_file_write(VaultFile *vf, const void *buf, size_t n,
                             off_t off)
{
    GcFile *f = (GcFile *)vf;
    uint64_t size;
    g_rw_lock_writer_lock(&f->node->content);
    ssize_t r = current_size(f, &size);
    if (!r && (uint64_t)off / PLAIN_BS > size / PLAIN_BS)
        r = pad_last_block(f, size);
    if (!r)
        r = content_write(f, buf, n, (uint64_t)off);
    g_rw_lock_writer_unlock(&f->node->content);
    return r;
}

static int truncate_locked(GcFile *f, uint64_t size)
{
    static const uint8_t zero;
    Gc *g = (Gc *)f->base.v;
    uint64_t old = 0;
    int r = current_size(f, &old);
    if (r)
        return r;
    if (size == 0) {
        if (ftruncate(f->fd, 0))
            return -errno;
        f->node->have_id = false;       /* the header is gone too */
        return 0;
    }
    if (size == old)
        return 0;
    if (size > old) {
        if (old && (old - 1) / PLAIN_BS != (size - 1) / PLAIN_BS &&
            (r = pad_last_block(f, old)))
            return r;
        if (size % PLAIN_BS == 0 && load_id(f) == 1 &&
            (old % PLAIN_BS == 0 ||
             (old - 1) / PLAIN_BS != (size - 1) / PLAIN_BS))
            return ftruncate(f->fd, (off_t)cipher_size(g, size)) ? -errno : 0;
        /* Writing the last byte creates the rest as a hole. */
        ssize_t n = content_write(f, &zero, 1, size - 1);
        return n < 0 ? (int)n : 0;
    }
    uint8_t keep[PLAIN_BS];
    uint64_t block = size / PLAIN_BS;
    size_t tail = size % PLAIN_BS;
    if (tail) {
        ssize_t n = content_read(f, keep, tail, block * PLAIN_BS);
        if (n < 0)
            return (int)n;
    }
    if (ftruncate(f->fd, (off_t)(HEADER_LEN + block * g->cipher_bs)))
        return -errno;
    if (tail) {
        ssize_t n = content_write(f, keep, tail, block * PLAIN_BS);
        wipe(keep, sizeof keep);
        if (n < 0)
            return (int)n;
    }
    return 0;
}

static int gc_file_truncate(VaultFile *vf, off_t size)
{
    GcFile *f = (GcFile *)vf;
    g_rw_lock_writer_lock(&f->node->content);
    int r = truncate_locked(f, (uint64_t)size);
    g_rw_lock_writer_unlock(&f->node->content);
    return r;
}

/* Opens a file that its owner may write but not read. We have to read, so the
 * permission is lent for a moment. Returns a descriptor or an error. */
static int open_unreadable(int dfd, const char *cname, int oflags)
{
    struct stat st;
    int fd = -EACCES, item = openat(dfd, cname, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (item < 0)
        return -errno;
    if (!fstat(item, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0600) == 0200 &&
        !chmod_fd(item, st.st_mode | 0400)) {
        fd = openat(dfd, cname, oflags);
        if (fd < 0)
            fd = -errno;
        chmod_fd(item, st.st_mode);
    }
    close(item);
    return fd;
}

static int gc_file_open(Vault *v, const char *path, int flags, mode_t mode,
                        VaultFile **out)
{
    Gc *g = (Gc *)v;
    g_auto(CName) c = {0};
    struct stat st;
    /* Changing part of a block means reading it first. */
    int access = (flags & O_ACCMODE) == O_RDONLY ? O_RDONLY : O_RDWR;
    int oflags = access | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK;
    int dfd = locate(g, path, &c), fd = -1, r = 0;
    if (dfd < 0)
        return dfd;
    if (!path[1])
        r = -EISDIR;
    for (int attempt = 0; !r && fd < 0 && attempt < 3; attempt++) {
        if (!(flags & O_EXCL) || !(flags & O_CREAT)) {
            fd = openat(dfd, c.name, oflags);
            if (fd >= 0)
                break;
            r = -errno;
            if (r == -EACCES && (flags & O_ACCMODE) == O_WRONLY &&
                (fd = open_unreadable(dfd, c.name, oflags)) >= 0) {
                r = 0;
                break;
            }
            if (r != -ENOENT || !(flags & O_CREAT))
                break;
            r = 0;
        }
        bool wrote_name;
        long_lock(g, &c);
        r = long_name_write(dfd, &c, &wrote_name);
        fd = r ? -1 : openat(dfd, c.name, oflags | O_CREAT | O_EXCL, mode);
        if (!r && fd < 0) {
            r = -errno;
            if (wrote_name)
                long_name_drop(dfd, c.name);
            if (r == -EEXIST && !(flags & O_EXCL))
                r = 0;          /* somebody else just made it */
        }
        long_unlock(g, &c);
    }
    close(dfd);
    if (r || fd < 0)
        return r ? r : -EIO;
    if (fstat(fd, &st))
        r = -errno;
    else if (!S_ISREG(st.st_mode))
        r = S_ISDIR(st.st_mode) ? -EISDIR : -EINVAL;
    if (r) {
        close(fd);
        return r;
    }
    GcFile *f = g_new0(GcFile, 1);
    f->base.v = v;
    f->fd = fd;
    f->node = node_get(g, &st);
    f->path = g_strdup(path);
    if ((flags & O_TRUNC) && st.st_size) {
        r = gc_file_truncate(&f->base, 0);
        if (r) {
            gocryptfs_backend.file_close(&f->base, true);
            return r;
        }
    }
    *out = &f->base;
    return 0;
}

static int gc_file_stat(VaultFile *vf, struct stat *st)
{
    GcFile *f = (GcFile *)vf;
    if (fstat(f->fd, st))
        return -errno;
    st->st_size = (off_t)plain_size((Gc *)vf->v, (uint64_t)st->st_size);
    return 0;
}

static int gc_file_sync(VaultFile *vf)
{
    int fd = ((GcFile *)vf)->fd;
    return fsync(fd) && errno != EINVAL && errno != EROFS ? -errno : 0;
}

static int gc_file_close(VaultFile *vf, bool alive)
{
    GcFile *f = (GcFile *)vf;
    Gc *g = (Gc *)vf->v;
    (void)alive;                /* the table outlives the keys */
    /* Leave the table before close(): if the file was deleted, its inode number
     * is free from then on, and a new file that gets it must not find the old
     * one's id here. It would be written without a header. */
    g_mutex_lock(&g->open_lock);
    if (--f->node->refs == 0) {
        g_hash_table_steal(g->open_nodes, f->node);
        node_free(f->node);
    }
    g_mutex_unlock(&g->open_lock);
    int r = close(f->fd) ? -errno : 0;
    g_free(f->path);
    g_free(f);
    return r;
}

/* ======================================================================== */
/* Life cycle                                                                */
/* ======================================================================== */

static Gc *gc_new(const char *dir, const Conf *c, const uint8_t *master,
                  bool read_only, GError **error)
{
    int root = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct statfs fs;
    if (root < 0) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    "The vault's folder cannot be opened: %s.",
                    g_strerror(errno));
        return NULL;
    }
    Gc *g = g_new0(Gc, 1);
    vault_base_init(&g->base, &gocryptfs_backend, dir, read_only);
    g->root = root;
    g->flags = c->flags;
    g->long_name_max = c->long_name_max ? c->long_name_max : 255;
    /* On btrfs, fallocate() on existing data wastes space for nothing. */
    g->prealloc = !fstatfs(root, &fs) && fs.f_type != BTRFS_SUPER_MAGIC;
    g_mutex_init(&g->dir_lock);
    g_rw_lock_init(&g->diriv_lock);
    g_mutex_init(&g->long_lock);
    g_mutex_init(&g->open_lock);
    g->open_nodes = g_hash_table_new(node_hash, node_equal);

    bool hkdf = c->flags & F_HKDF;
    uint8_t *k = secret_new(64);
    if (c->flags & F_XCHACHA) {
        hkdf_sha256(master, KEY_LEN,
                    "XChaCha20-Poly1305 file content encryption", k, 32);
        g->content = sealer_new(SEAL_XCHACHA20_POLY1305, NULL, k, 32, 24);
        g->base.cipher = g_strdup("XChaCha20-Poly1305");
    } else if (c->flags & F_AES_SIV) {
        if (hkdf)
            hkdf_sha256(master, KEY_LEN, "AES-SIV file content encryption", k,
                        64);
        else
            SHA512(master, KEY_LEN, k);
        g->content = sealer_new(SEAL_AES_SIV, NULL, k, 64, 16);
        g->base.cipher = g_strdup("AES-SIV");
    } else {
        if (hkdf)
            hkdf_sha256(master, KEY_LEN, "AES-GCM file content encryption", k,
                        32);
        else
            memcpy(k, master, 32);
        g->content = sealer_new(SEAL_AES_GCM, NULL, k, 32, 16);
        g->base.cipher = g_strdup("AES-256-GCM");
    }
    g->cipher_bs = PLAIN_BS + sealer_overhead(g->content);
    if (hkdf)
        hkdf_sha256(master, KEY_LEN, "EME filename encryption", k, 32);
    else
        memcpy(k, master, 32);
    g->names = eme_new(k);
    secret_free(k, 64);
    return g;
}

static Vault *gc_open(const char *dir, const VaultSecret *secret,
                      VaultOpenFlags flags, const char *state_dir,
                      VaultKey *key, GError **error)
{
    (void)state_dir;
    g_autoptr(Conf) c = conf_load(dir, error);
    Gc *g = NULL;
    if (!c)
        return NULL;
    uint8_t *master = secret_new(KEY_LEN), *kek = secret_new(KEY_LEN);
    if (conf_unlock(c, secret, master, kek, error)) {
        g = gc_new(dir, c, master, flags & VAULT_OPEN_READ_ONLY, error);
        if (g && key) {
            memcpy(key->data, kek, KEY_LEN);
            key->len = KEY_LEN;
        }
    }
    secret_free(master, KEY_LEN);
    secret_free(kek, KEY_LEN);
    return (Vault *)g;
}

static int gc_shutdown(Vault *v)
{
    Gc *g = (Gc *)v;
    /* "Locked" should mean that a stick can be pulled now. */
    int r = !v->read_only && vault_generation(v) && syncfs(g->root) ? -errno : 0;
    dir_cache_clear(g);
    g_clear_pointer(&g->content, sealer_free);
    g_clear_pointer(&g->names, eme_free);
    close(g->root);
    g->root = -1;
    return r;
}

static void gc_free(Vault *v)
{
    Gc *g = (Gc *)v;
    g_hash_table_unref(g->open_nodes);
    g_mutex_clear(&g->dir_lock);
    g_rw_lock_clear(&g->diriv_lock);
    g_mutex_clear(&g->long_lock);
    g_mutex_clear(&g->open_lock);
    g_free(g);
}

static const char *const gc_ciphers[] = {"AES-256-GCM", "XChaCha20-Poly1305",
                                         NULL};

static bool gc_create(const char *dir, const VaultCreateOptions *o,
                      const char *password, VaultKey *key, GError **error)
{
    g_autoptr(Conf) c = g_new0(Conf, 1);
    c->creator = g_strdup("TuxFS");
    c->flags = F_HKDF;
    if (o->cipher && g_str_equal(o->cipher, gc_ciphers[1]))
        c->flags |= F_XCHACHA;
    else
        c->flags |= F_GCM_IV128 | (o->aes_siv ? F_AES_SIV : 0);
    if (o->plaintext_names) {
        c->flags |= F_PLAINTEXT_NAMES;
    } else {
        c->flags |= F_EME_NAMES | F_LONG_NAMES | F_RAW64;
        if (!o->deterministic_names)
            c->flags |= F_DIR_IV;
        if (o->long_name_max && o->long_name_max != 255) {
            c->flags |= F_LONG_NAME_MAX;
            c->long_name_max = o->long_name_max;
        }
    }
    c->n = UINT64_C(1) << (o->scrypt_log_n ? o->scrypt_log_n : DEFAULT_LOG_N);

    uint8_t *master = secret_new(KEY_LEN);
    random_bytes(master, KEY_LEN);
    bool ok = conf_set_password(c, master, password, key, error) &&
              conf_save(dir, c, error);
    secret_free(master, KEY_LEN);
    if (ok && (c->flags & F_DIR_IV)) {
        int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        int r = fd < 0 ? -errno : diriv_create(fd);
        if (r) {
            g_set_error(error, G_IO_ERROR, g_io_error_from_errno(-r),
                        "Could not write " DIRIV_NAME ": %s", g_strerror(-r));
            if (fd >= 0)
                unlinkat(fd, CONF_NAME, 0);
            ok = false;
        }
        if (fd >= 0)
            close(fd);
    }
    return ok;
}

static bool gc_derive(const char *dir, const VaultSecret *secret, VaultKey *key,
                      GError **error)
{
    g_autoptr(Conf) c = conf_load(dir, error);
    if (!c)
        return false;
    uint8_t *master = secret_new(KEY_LEN);
    bool ok = conf_unlock(c, secret, master, key->data, error);
    key->len = KEY_LEN;
    secret_free(master, KEY_LEN);
    return ok;
}

static bool gc_change_password(const char *dir, const VaultSecret *old,
                               const char *new_password, VaultKey *key,
                               GError **error)
{
    g_autoptr(Conf) c = conf_load(dir, error);
    if (!c)
        return false;
    uint8_t *master = secret_new(KEY_LEN), *kek = secret_new(KEY_LEN);
    bool ok = conf_unlock(c, old, master, kek, error);
    if (ok) {
        c->n = MAX(c->n, UINT64_C(1) << DEFAULT_LOG_N);
        ok = conf_set_password(c, master, new_password, key, error) &&
             conf_save(dir, c, error);
    }
    secret_free(master, KEY_LEN);
    secret_free(kek, KEY_LEN);
    return ok;
}

/* ---- recovery ------------------------------------------------------------ */

char *gocryptfs_recovery_key(const char *dir, const VaultSecret *secret,
                             GError **error)
{
    g_autoptr(Conf) c = conf_load(dir, error);
    char *out = NULL;
    if (!c)
        return NULL;
    uint8_t *master = secret_new(KEY_LEN), *kek = secret_new(KEY_LEN);
    if (conf_unlock(c, secret, master, kek, error)) {
        /* Same grouping as gocryptfs prints, so either program takes it. */
        char *hex = hex_encode(master, KEY_LEN, false);
        out = g_malloc(KEY_LEN * 2 + 8);
        for (int i = 0; i < 8; i++) {
            memcpy(out + i * 9, hex + i * 8, 8);
            out[i * 9 + 8] = i < 7 ? '-' : 0;
        }
        wipe(hex, KEY_LEN * 2);
        g_free(hex);
    }
    secret_free(master, KEY_LEN);
    secret_free(kek, KEY_LEN);
    return out;
}

/* What speaks for a key and against it. */
typedef struct {
    int   budget;               /* items still to look at */
    bool  proven;               /* some content decrypts with it */
    guint names, bad_names, bad_files;
} Evidence;

/* Any content that decrypts proves the key. A single damaged file proves nothing. */
static void key_try(Gc *g, const char *path, Evidence *ev)
{
    GPtrArray *list = NULL;
    guint damage = vault_damage_count(&g->base);
    if (vault_list(&g->base, path, true, &list))
        return;
    ev->names += list->len;
    ev->bad_names += vault_damage_count(&g->base) - damage;
    for (guint i = 0; !ev->proven && i < list->len && --ev->budget > 0; i++) {
        VaultEntry *e = list->pdata[i];
        g_autofree char *p = vault_path_join(path, e->name);
        if (S_ISREG(e->st.st_mode) && e->st.st_size) {
            VaultFile *f;
            uint8_t b[PLAIN_BS];
            if (vault_file_open(&g->base, p, O_RDONLY, 0, &f))
                continue;
            /* A hole in a file reads as zeros with any key, so zeros say nothing. */
            off_t last = (e->st.st_size - 1) / PLAIN_BS * PLAIN_BS;
            ssize_t n = vault_file_read(f, b, sizeof b, 0);
            if (n > 0 && all_zero(b, (size_t)n) && last)
                n = vault_file_read(f, b, sizeof b, last);
            vault_file_close(f);
            ev->proven = n > 0 && !all_zero(b, (size_t)n);
            ev->bad_files += n == -EIO;
        } else if (S_ISDIR(e->st.st_mode)) {
            key_try(g, p, ev);
        }
    }
    g_ptr_array_unref(list);
}

static bool key_fits(Gc *g)
{
    Evidence ev = {.budget = 5000};
    key_try(g, "/", &ev);
    if (ev.proven || (!ev.bad_files && !ev.bad_names))
        return true;            /* or there is nothing to try it on */
    /* With a wrong key, one name in 256 seems to decrypt by chance. */
    return !(g->flags & F_PLAINTEXT_NAMES) && ev.names > ev.bad_names;
}

bool gocryptfs_reset_password(const char *dir, const char *recovery_key,
                              const char *new_password, GError **error)
{
    g_autoptr(Conf) c = conf_load(dir, error);
    if (!c)
        return false;
    uint8_t *master = secret_new(KEY_LEN);
    char *hex = secret_new(KEY_LEN * 2 + 1);
    size_t n = 0;
    bool ok = true;
    for (const char *p = recovery_key; *p && ok; p++) {
        if (g_ascii_isspace(*p) || *p == '-')
            continue;
        ok = n < KEY_LEN * 2;
        if (ok)
            hex[n++] = *p;
    }
    ok = ok && hex_decode(hex, master, KEY_LEN);
    secret_free(hex, KEY_LEN * 2 + 1);
    if (!ok)
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                            "A recovery key has 64 digits from 0 to 9 and a "
                            "to f.");
    if (ok) {
        Gc *g = gc_new(dir, c, master, true, error);
        ok = g != NULL;
        if (g && !key_fits(g)) {
            g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                                "This recovery key belongs to another vault.");
            ok = false;
        }
        vault_unref((Vault *)g);
    }
    if (ok) {
        /* Keep the old file: a wrong key would otherwise be final. */
        g_autofree char *conf = g_build_filename(dir, CONF_NAME, NULL);
        g_autofree char *data = NULL;
        gsize len;
        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        ok = g_file_get_contents(conf, &data, &len, error) &&
             write_file_atomic(dfd, CONF_NAME ".bak", data, len, 0400, error);
        if (dfd >= 0)
            close(dfd);
    }
    ok = ok && conf_set_password(c, master, new_password, NULL, error) &&
         conf_save(dir, c, error);
    secret_free(master, KEY_LEN);
    return ok;
}

const Backend gocryptfs_backend = {
    .type = VAULT_GOCRYPTFS,
    .config_name = CONF_NAME,
    .ciphers = gc_ciphers,
    .create = gc_create,
    .open = gc_open,
    .derive = gc_derive,
    .change_password = gc_change_password,
    .shutdown = gc_shutdown,
    .free = gc_free,
    .stat = gc_stat,
    .list = gc_list,
    .mkdir = gc_mkdir,
    .rmdir = gc_rmdir,
    .unlink = gc_unlink,
    .rename = gc_rename,
    .symlink = gc_symlink,
    .readlink = gc_readlink,
    .link = gc_link,
    .chmod = gc_chmod,
    .chown = gc_chown,
    .utimens = gc_utimens,
    .statvfs = gc_statvfs,
    .sync = gc_sync,
    .file_open = gc_file_open,
    .file_read = gc_file_read,
    .file_write = gc_file_write,
    .file_truncate = gc_file_truncate,
    .file_stat = gc_file_stat,
    .file_sync = gc_file_sync,
    .file_close = gc_file_close,
};
