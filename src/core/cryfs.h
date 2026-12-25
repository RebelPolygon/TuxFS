/* TuxFS - internals of the CryFS backend.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_CRYFS_H
#define TUXFS_CRYFS_H

#include "backend.h"

#define CRY_CONF_NAME       "cryfs.config"
#define CRY_OUTER_KEY       32
#define CRY_INNER_KEY       56      /* the longest cipher key, MARS-448 */
#define CRY_DERIVED_KEY     (CRY_OUTER_KEY + CRY_INNER_KEY)

typedef struct {
    uint8_t b[16];
} BlockId;

static inline bool id_equal(const BlockId *a, const BlockId *b)
{
    return !memcmp(a, b, sizeof *a);
}

/* ---- cryfs.config --------------------------------------------------------- */

typedef struct {
    const char        *name;
    SealKind           kind;
    const BlockCipher *bc;
    uint8_t            key_len, iv_len;
} CryCipher;

typedef struct {
    uint64_t  n;                    /* scrypt parameters */
    uint32_t  r, p;
    uint8_t   salt[64];
    size_t    salt_len;
    uint8_t  *derived;              /* CRY_DERIVED_KEY bytes, locked memory */

    const CryCipher *cipher;
    uint8_t  *key;                  /* CRY_INNER_KEY bytes, locked memory */
    BlockId   root;
    char     *version, *created_with, *last_opened_with;
    uint64_t  block_size;
    uint8_t   fs_id[16];
    bool      exclusive;            /* bound to one client */
    uint32_t  exclusive_client;
} CryConfig;

extern const char *const cry_cipher_names[];

const CryCipher *cry_cipher_find(const char *name);
CryConfig *cry_config_new(const char *cipher, bool fast_kdf);
CryConfig *cry_config_load(const char *dir, const VaultSecret *secret,
                           GError **error);
bool       cry_config_set_password(CryConfig *c, const char *password,
                                   GError **error);
bool       cry_config_save(const CryConfig *c, const char *dir, GError **error);
void       cry_config_free(CryConfig *c);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(CryConfig, cry_config_free)

/* ---- block store ----------------------------------------------------------- */

/* The decrypted payload of one CryFS block, always `payload` bytes long. */
typedef struct Block Block;
struct Block {
    BlockId  id;
    uint8_t *data;
    uint8_t  stamp[16];             /* tells apart what is on disk, see below */
    guint    refs;
    bool     dirty;
    bool     fresh;                 /* not on disk yet */
    bool     busy;                  /* part of the flush that is going on */
    gint64   loaded, used;
    Block   *prev, *next;           /* least recently used first */
};

typedef struct Versions Versions;

typedef struct {
    BlockId id;
    bool    expendable;             /* of a deleted item, which nobody misses */
    bool    gone;
} Doomed;

typedef struct {
    Vault     *v;                   /* for damage reports */
    int        root;
    int        lock_fd;             /* keeps others out, or -1 */
    size_t     disk_size;           /* of every block file */
    size_t     payload;
    Sealer    *sealer;
    uint32_t   client;
    Versions  *versions;
    char      *versions_path;       /* NULL: nothing is kept */
    char      *journal_path;
    GHashTable *cache;              /* BlockId* -> Block* */
    Block      lru;                 /* list head */
    guint      n_dirty;
    guint      max_cached, max_dirty;
    GArray    *doomed;              /* Doomed: deleted when a flush is complete */
    GArray    *news;                /* BlockIds written since the last flush */
    uint64_t   written;             /* bytes in new block files so far */
    uint8_t    folders[4096];       /* 1: new blocks can go there, 2: not */
    uint8_t   *plain, *sealed;      /* scratch */
} BlockStore;

/* state_dir may be NULL. Completes a flush that was cut short, for a volume opened
 * read-only just in memory. */
BlockStore *blocks_open(Vault *v, int root, const CryConfig *c, uint32_t client,
                        const char *state_dir, GError **error);
/* Drops everything that is not on disk; flush first. */
int    blocks_close(BlockStore *s, bool save_versions);
/* Both return the block with a reference that blocks_put() gives back. */
int    blocks_get(BlockStore *s, const BlockId *id, Block **out);
Block *blocks_new(BlockStore *s);
void   blocks_put(BlockStore *s, Block *b);
void   blocks_dirty(BlockStore *s, Block *b);
/* The block with this id, emptied, whatever is on the disk under that name. */
Block *blocks_blank(BlockStore *s, const BlockId *id);
void   blocks_delete(BlockStore *s, const BlockId *id, bool expendable);

/* Writes blocks that nothing on the disk refers to yet. */
int    blocks_write_new(BlockStore *s);
/* Writes everything that has changed, as one transaction: at no time does the disk
 * refer to a block that is not there, nor is a tree half updated for good. To be
 * called after blocks_write_new(). The middle part, which waits for the disk, neither
 * touches the store nor needs its lock. After a failure, all of it is still to do. */
typedef struct Flush Flush;
Flush *blocks_flush_begin(BlockStore *s);
int    blocks_flush_run(Flush *f);
void   blocks_flush_end(BlockStore *s, Flush *f, int r);
void   blocks_expire(BlockStore *s, gint64 now);
void   blocks_forget_versions(BlockStore *s);

guint    id_hash(gconstpointer id);
gboolean id_equal_g(gconstpointer a, gconstpointer b);

#endif
