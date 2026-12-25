/* TuxFS - what a vault format has to implement. Internal to src/core.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_BACKEND_H
#define TUXFS_BACKEND_H

#include "crypto.h"
#include "vault.h"

typedef struct Backend Backend;

struct Vault {
    const Backend *be;
    gint           refs;
    char          *dir;
    bool           read_only;
    char          *cipher;
    GRWLock        life;            /* readers: calls; writer: vault_lock() */
    bool           locked;
    gint64         last_use;        /* atomic */
    guint          generation;      /* atomic */
    GMutex         damage_lock;
    guint          damage_count;
    bool           rolled_back;
    char          *last_damage;
    int            unwritten;       /* atomic, see vault_unwritten() */
};

struct VaultFile {
    Vault *v;
    bool   writable;
};

struct Backend {
    VaultType   type;
    const char *config_name;
    const char *const *ciphers;

    bool   (*create)(const char *dir, const VaultCreateOptions *o,
                     const char *password, VaultKey *key, GError **error);
    Vault *(*open)(const char *dir, const VaultSecret *secret,
                   VaultOpenFlags flags, const char *state_dir, VaultKey *key,
                   GError **error);
    /* Checks the secret with nothing but the config. */
    bool   (*derive)(const char *dir, const VaultSecret *secret, VaultKey *key,
                     GError **error);
    bool   (*change_password)(const char *dir, const VaultSecret *old,
                              const char *new_password, VaultKey *key,
                              GError **error);

    /* Called once, with no other call running. Frees keys and caches; the
     * Vault itself and files still open stay allocated. */
    int    (*shutdown)(Vault *v);
    void   (*free)(Vault *v);

    int (*stat)(Vault *v, const char *path, struct stat *st);
    int (*list)(Vault *v, const char *path, bool stats, GPtrArray *out);
    int (*mkdir)(Vault *v, const char *path, mode_t mode);
    int (*rmdir)(Vault *v, const char *path);
    int (*unlink)(Vault *v, const char *path);
    int (*rename)(Vault *v, const char *from, const char *to, unsigned flags);
    int (*symlink)(Vault *v, const char *target, const char *path);
    int (*readlink)(Vault *v, const char *path, char **target);
    int (*link)(Vault *v, const char *from, const char *to);
    int (*chmod)(Vault *v, const char *path, mode_t mode);
    int (*chown)(Vault *v, const char *path, uid_t uid, gid_t gid);
    int (*utimens)(Vault *v, const char *path, const struct timespec ts[2]);
    int (*statvfs)(Vault *v, struct statvfs *st);
    int (*sync)(Vault *v);
    void (*accept_state)(Vault *v);             /* optional */

    int     (*file_open)(Vault *v, const char *path, int flags, mode_t mode,
                         VaultFile **out);
    ssize_t (*file_read)(VaultFile *f, void *buf, size_t n, off_t off);
    ssize_t (*file_write)(VaultFile *f, const void *buf, size_t n, off_t off);
    int     (*file_truncate)(VaultFile *f, off_t size);
    int     (*file_stat)(VaultFile *f, struct stat *st);
    int     (*file_flush)(VaultFile *f);        /* optional */
    int     (*file_sync)(VaultFile *f);
    /* alive is false if the vault was locked meanwhile. */
    int     (*file_close)(VaultFile *f, bool alive);
};

extern const Backend gocryptfs_backend, cryfs_backend;

void vault_base_init(Vault *v, const Backend *be, const char *dir,
                     bool read_only);

/* Replaces dir/name atomically and durably. mode as for open(). */
bool write_file_atomic(int dirfd, const char *name, const void *data,
                       size_t len, mode_t mode, GError **error);
bool read_file_at(int dirfd, const char *name, size_t max, uint8_t **data,
                  size_t *len);             /* sets errno on failure */
/* For reading. Only a regular file: a pipe put there would keep us waiting forever.
 * Returns -errno on failure. */
int     open_regular(int dirfd, const char *name);
ssize_t pread_full(int fd, void *buf, size_t n, off_t off);
int  pwrite_full(int fd, const void *buf, size_t n, off_t off);
bool dir_is_empty(int dirfd);

char *gocryptfs_recovery_key(const char *dir, const VaultSecret *secret,
                             GError **error);
bool gocryptfs_reset_password(const char *dir, const char *recovery_key,
                              const char *new_password, GError **error);

#endif
