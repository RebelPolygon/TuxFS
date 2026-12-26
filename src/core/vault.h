/* TuxFS - an open vault, whatever its on-disk format.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Counterpart of DroidFS's EncryptedVolume. Paths are absolute, '/'-separated
 * byte strings inside the vault; they need not be valid UTF-8. Calls that
 * return int give 0 or a negative errno. Everything here is thread-safe. */
#ifndef TUXFS_VAULT_H
#define TUXFS_VAULT_H

#include <gio/gio.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

/* Same numbering as DroidFS's volume types. */
typedef enum {
    VAULT_UNKNOWN = -1,
    VAULT_GOCRYPTFS = 0,
    VAULT_CRYFS = 1,
} VaultType;

#define VAULT_ERROR (vault_error_quark())
typedef enum {
    VAULT_ERROR_FAILED,
    VAULT_ERROR_CONFIG,         /* config missing, unreadable or malformed */
    VAULT_ERROR_PASSWORD,
    VAULT_ERROR_UNSUPPORTED,    /* a variant we cannot open */
    VAULT_ERROR_REPLACED,       /* not the vault last seen at this path */
    VAULT_ERROR_SINGLE_CLIENT,  /* CryFS volume bound to another client */
    VAULT_ERROR_ROLLED_BACK,    /* CryFS volume is older than last time */
    VAULT_ERROR_UNWRITTEN,      /* changes that cannot be written are in memory */
    VAULT_ERROR_IN_USE,         /* another program has it open */
} VaultErrorCode;
GQuark vault_error_quark(void);

typedef struct Vault Vault;
typedef struct VaultFile VaultFile;

/* Either a password, or the key once derived from it: the latter is what the
 * keyring stores, so that the password itself never is. */
typedef struct {
    const char    *password;
    const uint8_t *key;
    size_t         key_len;
} VaultSecret;

#define VAULT_MAX_KEY 88        /* CryFS; gocryptfs uses 32 */
typedef struct {
    uint8_t *data;              /* secret_new() memory of VAULT_MAX_KEY */
    size_t   len;
} VaultKey;
void vault_key_clear(VaultKey *k);

typedef enum {
    VAULT_OPEN_READ_ONLY       = 1 << 0,
    VAULT_OPEN_ACCEPT_REPLACED = 1 << 1,  /* after VAULT_ERROR_REPLACED */
    VAULT_OPEN_UNBIND_CLIENT   = 1 << 2,  /* after VAULT_ERROR_SINGLE_CLIENT */
    VAULT_OPEN_ACCEPT_OLDER    = 1 << 3,  /* after VAULT_ERROR_ROLLED_BACK */
} VaultOpenFlags;

typedef struct {
    VaultType   type;
    const char *cipher;         /* one of vault_ciphers(), NULL = default */
    bool        plaintext_names;/* gocryptfs only */
    int         scrypt_log_n;   /* gocryptfs only, 0 = default */
    /* Test hooks for layouts the app does not offer. */
    bool        aes_siv, deterministic_names;
    int         long_name_max;
    bool        fast_kdf;       /* CryFS: test-strength scrypt */
    int         block_size;     /* CryFS, 0 = default */
} VaultCreateOptions;

typedef struct {
    char       *name;
    struct stat st;             /* st_size of directories is not meaningful */
} VaultEntry;
void vault_entry_free(VaultEntry *e);

/* ---- life cycle -------------------------------------------------------- */

VaultType    vault_detect(const char *dir);
const char  *vault_type_name(VaultType t);
const char *const *vault_ciphers(VaultType t);  /* first one is the default */

/* If key is not NULL, it receives the derived key: opening the vault with it
 * saves a second, slow derivation. */
bool   vault_create(const char *dir, const VaultCreateOptions *o,
                    const char *password, VaultKey *key, GError **error);
/* state_dir keeps CryFS rollback-protection data. */
Vault *vault_open(const char *dir, const VaultSecret *secret,
                  VaultOpenFlags flags, const char *state_dir, VaultKey *key,
                  GError **error);
/* Only checks the secret, for which the config file is enough. */
bool   vault_derive_key(const char *dir, const VaultSecret *secret, VaultKey *key,
                        GError **error);
/* key, if not NULL, receives the key derived from the new password. */
bool   vault_change_password(const char *dir, const VaultSecret *old,
                             const char *new_password, VaultKey *key,
                             GError **error);

/* gocryptfs "master key": opens the vault when the password is lost. */
char  *vault_recovery_key(const char *dir, const VaultSecret *secret,
                          GError **error);
bool   vault_reset_password(const char *dir, const char *recovery_key,
                            const char *new_password, GError **error);

Vault *vault_ref(Vault *v);
void   vault_unref(Vault *v);
/* Waits for running calls, writes everything out and wipes the keys. Later
 * calls fail with -ENODEV. Returns the outcome of the final write. */
int    vault_lock(Vault *v);
bool   vault_is_locked(Vault *v);

VaultType   vault_type(const Vault *v);
bool        vault_read_only(const Vault *v);
const char *vault_dir(const Vault *v);
const char *vault_cipher(const Vault *v);
/* Monotonic time of the last read or change, for idle locking. */
gint64      vault_last_use(const Vault *v);
/* Goes up with every change, whoever makes it. */
guint       vault_generation(const Vault *v);
/* Blocks or names that failed verification since the vault was opened. */
guint       vault_damage_count(const Vault *v);
void        vault_report_damage(Vault *v, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
char       *vault_last_damage(Vault *v);
/* Changes gather in memory for a moment. If they cannot be written, they stay there,
 * and this is the reason (as -errno). 0 if all is well. */
int         vault_unwritten(Vault *v);
/* Whether some of the damage is blocks that are older than last time. */
bool        vault_rolled_back(Vault *v);
/* Accepts that, forgetting the versions seen, and starts counting damage over. */
void        vault_accept_state(Vault *v);

/* ---- files ------------------------------------------------------------- */

int  vault_stat(Vault *v, const char *path, struct stat *st);
/* Elements are VaultEntry*, unsorted, without "." and "..". Without stats,
 * only the type bits of st_mode and st_ino are filled in. */
int  vault_list(Vault *v, const char *path, bool stats, GPtrArray **out);
int  vault_mkdir(Vault *v, const char *path, mode_t mode);
int  vault_rmdir(Vault *v, const char *path);
int  vault_unlink(Vault *v, const char *path);
/* flags as for renameat2(); RENAME_NOREPLACE is always supported. */
int  vault_rename(Vault *v, const char *from, const char *to, unsigned flags);
int  vault_symlink(Vault *v, const char *target, const char *path);
int  vault_readlink(Vault *v, const char *path, char **target);
int  vault_link(Vault *v, const char *from, const char *to);
int  vault_chmod(Vault *v, const char *path, mode_t mode);
int  vault_chown(Vault *v, const char *path, uid_t uid, gid_t gid);
int  vault_utimens(Vault *v, const char *path, const struct timespec ts[2]);
int  vault_statvfs(Vault *v, struct statvfs *st);
int  vault_sync(Vault *v);

/* O_ACCMODE, O_CREAT, O_EXCL and O_TRUNC are honoured. */
int  vault_file_open(Vault *v, const char *path, int flags, mode_t mode,
                     VaultFile **out);
/* May return less than n only at the end of the file. */
ssize_t vault_file_read(VaultFile *f, void *buf, size_t n, off_t off);
ssize_t vault_file_write(VaultFile *f, const void *buf, size_t n, off_t off);
int  vault_file_truncate(VaultFile *f, off_t size);
int  vault_file_stat(VaultFile *f, struct stat *st);
/* Hands everything to the operating system, so that a full disk shows up now;
 * vault_file_sync() also waits until it is on the disk. */
int  vault_file_flush(VaultFile *f);
int  vault_file_sync(VaultFile *f);
/* Reports write errors that had not surfaced before. Always frees f. */
int  vault_file_close(VaultFile *f);

/* ---- conveniences ------------------------------------------------------ */

/* Fails with -EFBIG above max_size (0 = no limit). */
int   vault_load(Vault *v, const char *path, size_t max_size, GBytes **out);
/* Writes to a temporary sibling, then renames over path. */
int   vault_store(Vault *v, const char *path, const void *data, size_t len);
char *vault_path_join(const char *dir, const char *name);
char *vault_path_parent(const char *path);
const char *vault_path_name(const char *path);
/* Whether path is dir itself or below it. */
bool  vault_path_within(const char *path, const char *dir);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(Vault, vault_unref)

#endif
