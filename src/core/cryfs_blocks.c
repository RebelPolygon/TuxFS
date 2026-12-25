/* TuxFS - CryFS's encrypted block store.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every block is a file ABC/DEF... named by its random 128-bit id, and all have
 * the same size. From the outside in (integers little-endian):
 *
 *   "cryfs;block;0\0" | u16 1 | sealed( u16 1 | id | u32 client | u64 version
 *                                       | payload )
 *
 * The id inside catches swapped files. Client and version catch old copies put
 * back in place: each client counts its writes to a block up, and everybody
 * remembers the highest count seen. That memory lives outside the volume.
 *
 * Trees and directories span blocks, so changing them takes several files. To
 * survive being killed half way, the changed blocks first go to a journal next
 * to that memory; opening the volume again completes the job. And to survive a
 * power cut, each step is on the disk before the next one begins. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cryfs.h"

#define DISK_HEADER         "cryfs;block;0"         /* with its NUL */
#define DISK_HEADER_LEN     sizeof(DISK_HEADER)
#define SEAL_HEADER_LEN     2
#define HEAD_LEN            (DISK_HEADER_LEN + SEAL_HEADER_LEN)
#define META_LEN            (2 + 16 + 4 + 8)

#define CACHE_BYTES         (64u << 20)
#define DIRTY_BYTES         (16u << 20)
#define MAX_AGE             (5 * G_USEC_PER_SEC)
#define MAX_IDLE            (2 * G_USEC_PER_SEC)

guint id_hash(gconstpointer id)
{
    guint h;
    memcpy(&h, id, sizeof h);       /* ids are random */
    return h;
}

gboolean id_equal_g(gconstpointer a, gconstpointer b)
{
    return id_equal(a, b);
}

/* ======================================================================== */
/* Known versions                                                            */
/* ======================================================================== */

/* An open-addressing table with one entry per block and client that wrote it.
 * Entries of one block share a probe sequence, as only the id is hashed. */

#define VERSIONS_MAGIC "tuxfs.cryfs.versions;1"

typedef struct {
    BlockId  id;
    uint64_t version;       /* highest seen from this client; 0 = free slot */
    uint32_t client;
    uint32_t latest;        /* 1: the block's current content is this one */
} VersionEntry;

struct Versions {
    VersionEntry *e;
    size_t cap, used;       /* cap is a power of two */
    bool   changed;
};

static Versions *versions_new(size_t expect)
{
    Versions *t = g_new0(Versions, 1);
    t->cap = 1024;
    while (t->cap * 2 < expect * 3)
        t->cap *= 2;
    t->e = g_new0(VersionEntry, t->cap);
    return t;
}

static void versions_free(Versions *t)
{
    if (t) {
        g_free(t->e);
        g_free(t);
    }
}

static size_t versions_slot(const Versions *t, const BlockId *id)
{
    uint64_t h;
    memcpy(&h, id->b + 8, 8);
    return (size_t)h & (t->cap - 1);
}

static VersionEntry *versions_find(Versions *t, const BlockId *id,
                                   uint32_t client, bool create)
{
    size_t i;
    for (i = versions_slot(t, id); t->e[i].version; i = (i + 1) & (t->cap - 1))
        if (t->e[i].client == client && id_equal(&t->e[i].id, id))
            return &t->e[i];
    if (!create)
        return NULL;
    if ((t->used + 1) * 3 > t->cap * 2) {
        Versions bigger = {g_new0(VersionEntry, t->cap * 2), t->cap * 2, 0,
                           true};
        for (size_t k = 0; k < t->cap; k++)
            if (t->e[k].version) {
                size_t s = versions_slot(&bigger, &t->e[k].id);
                while (bigger.e[s].version)
                    s = (s + 1) & (bigger.cap - 1);
                bigger.e[s] = t->e[k];
                bigger.used++;
            }
        g_free(t->e);
        *t = bigger;
        return versions_find(t, id, client, true);
    }
    t->used++;
    t->e[i] = (VersionEntry){.id = *id, .client = client};
    return &t->e[i];
}

/* Makes client's entry the latest one, or none if client is 0 (deleted). */
static void versions_set_latest(Versions *t, const BlockId *id, uint32_t client)
{
    for (size_t i = versions_slot(t, id); t->e[i].version;
         i = (i + 1) & (t->cap - 1))
        if (id_equal(&t->e[i].id, id))
            t->e[i].latest = client && t->e[i].client == client;
    t->changed = true;
}

/* Whether a block just read is acceptable; records it if so. */
static bool versions_check(Versions *t, const BlockId *id, uint32_t client,
                           uint64_t version)
{
    VersionEntry *e = versions_find(t, id, client, false);
    if (e && e->version > version)
        return false;           /* this client has written a newer one */
    if (e && e->version == version) {
        /* Its newest, but was it superseded by another client's? */
        return e->latest;
    }
    e = versions_find(t, id, client, true);
    e->version = version;
    versions_set_latest(t, id, client);
    return true;
}

static uint64_t versions_next(Versions *t, const BlockId *id, uint32_t client)
{
    const VersionEntry *e = versions_find(t, id, client, false);
    return e ? e->version + 1 : 1;
}

/* Only for blocks that did reach the disk: recording one that did not would
 * make the old block look like a rollback next time. */
static void versions_record(Versions *t, const BlockId *id, uint32_t client,
                            uint64_t version)
{
    versions_find(t, id, client, true)->version = version;
    versions_set_latest(t, id, client);
}

static Versions *versions_load(const char *path)
{
    FILE *f = path ? fopen(path, "re") : NULL;
    char magic[sizeof VERSIONS_MAGIC];
    uint64_t n = 0;
    if (!f)
        return versions_new(0);
    if (fread(magic, sizeof magic, 1, f) != 1 ||
        memcmp(magic, VERSIONS_MAGIC, sizeof magic) ||
        fread(&n, sizeof n, 1, f) != 1 || n > UINT32_MAX) {
        fclose(f);
        return NULL;
    }
    Versions *t = versions_new((size_t)n);
    for (uint64_t i = 0; i < n; i++) {
        VersionEntry d;
        if (fread(&d, sizeof d, 1, f) != 1 || !d.version) {
            versions_free(t);
            fclose(f);
            return NULL;
        }
        *versions_find(t, &d.id, d.client, true) = d;
    }
    fclose(f);
    t->changed = false;
    return t;
}

static int versions_save(Versions *t, const char *path)
{
    if (!path || !t->changed)
        return 0;
    g_autofree char *tmp = g_strconcat(path, ".tmp", NULL);
    uint64_t n = t->used;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f)
        return -errno;
    fwrite(VERSIONS_MAGIC, sizeof VERSIONS_MAGIC, 1, f);
    fwrite(&n, sizeof n, 1, f);
    for (size_t i = 0; i < t->cap; i++)
        if (t->e[i].version)
            fwrite(&t->e[i], sizeof t->e[i], 1, f);
    bool bad = ferror(f);
    if (fclose(f) || bad || rename(tmp, path)) {
        int r = -errno;
        unlink(tmp);
        return r ? r : -EIO;
    }
    t->changed = false;
    return 0;
}

/* ======================================================================== */
/* Block files                                                               */
/* ======================================================================== */

static void block_path(const BlockId *id, char out[34])
{
    static const char hex[] = "0123456789ABCDEF";
    char *o = out;
    for (int i = 0; i < 16; i++) {
        *o++ = hex[id->b[i] >> 4];
        if (i == 1)
            *o++ = '/';
        *o++ = hex[id->b[i] & 15];
    }
    *o = 0;
}

/* The random IV identifies one particular write of a block. */
static const uint8_t *stamp_of(const uint8_t *sealed)
{
    return sealed + HEAD_LEN;
}

static int block_read(BlockStore *s, Block *b)
{
    const BlockId *id = &b->id;
    char path[34];
    const char *what = NULL;
    uint16_t inner;
    uint32_t client;
    uint64_t version;
    block_path(id, path);
    int fd = open_regular(s->root, path);
    if (fd < 0) {
        if (fd == -ENOENT)
            vault_report_damage(s->v, "Block %s is missing", path);
        return fd == -ENOENT ? -EIO : fd;
    }
    ssize_t n = pread_full(fd, s->sealed, s->disk_size + 1, 0);
    close(fd);
    if (n < 0)
        return (int)n;
    if ((size_t)n != s->disk_size)
        what = "has the wrong size";
    else if (memcmp(s->sealed, DISK_HEADER "\0\1", HEAD_LEN))
        what = "has an unknown format";
    else if (!sealer_open(s->sealer, NULL, 0, s->sealed + HEAD_LEN,
                          s->disk_size - HEAD_LEN, s->plain))
        what = "failed verification";
    if (!what) {
        memcpy(&inner, s->plain, 2);
        memcpy(&client, s->plain + 18, 4);
        memcpy(&version, s->plain + 22, 8);
        client = GUINT32_FROM_LE(client);
        version = GUINT64_FROM_LE(version);
        if (GUINT16_FROM_LE(inner) != 1 || !client || !version)
            what = "has an unknown format";
        else if (memcmp(s->plain + 2, id, 16))
            what = "was exchanged for another block";
        else if (!versions_check(s->versions, id, client, version)) {
            what = "is older than the version seen before; it may have been "
                   "rolled back";
            __atomic_store_n(&s->v->rolled_back, true, __ATOMIC_RELAXED);
        }
    }
    if (what) {
        vault_report_damage(s->v, "Block %s %s", path, what);
        return -EIO;
    }
    memcpy(b->data, s->plain + META_LEN, s->payload);
    memcpy(b->stamp, stamp_of(s->sealed), sizeof b->stamp);
    return 0;
}

/* Encrypts a block into disk_size bytes at out; returns its version number. */
static uint64_t block_seal(BlockStore *s, const Block *b, uint8_t *out)
{
    uint16_t one = GUINT16_TO_LE(1);
    uint32_t client = GUINT32_TO_LE(s->client);
    uint64_t number = versions_next(s->versions, &b->id, s->client);
    uint64_t version = GUINT64_TO_LE(number);
    memcpy(s->plain, &one, 2);
    memcpy(s->plain + 2, &b->id, 16);
    memcpy(s->plain + 18, &client, 4);
    memcpy(s->plain + 22, &version, 8);
    memcpy(s->plain + META_LEN, b->data, s->payload);
    memcpy(out, DISK_HEADER, DISK_HEADER_LEN);
    memcpy(out + DISK_HEADER_LEN, &one, 2);
    sealer_seal(s->sealer, NULL, 0, s->plain, META_LEN + s->payload,
                out + HEAD_LEN);
    return number;
}

/* A changed block replaces the old file in one step; nothing refers to a new
 * one yet, so it can be written in place. CryFS skips file names of the wrong
 * length, should the temporary one be left behind. */
static int store(int root, const BlockId *id, const uint8_t *sealed, size_t size,
                 bool fresh)
{
    char path[34], tmp[40];
    block_path(id, path);
    g_snprintf(tmp, sizeof tmp, "%s%s", path, fresh ? "" : ".tmp");
    int flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW;
    int fd = openat(root, tmp, flags, 0644);
    if (fd < 0 && errno == ENOENT) {
        char dir[4] = {path[0], path[1], path[2], 0};
        if (mkdirat(root, dir, 0755) && errno != EEXIST)
            return -errno;
        fd = openat(root, tmp, flags, 0644);
    }
    if (fd < 0)
        return -errno;
    int r = pwrite_full(fd, sealed, size, 0);
    if (close(fd) && !r)
        r = -errno;
    if (!r && !fresh && renameat(root, tmp, root, path))
        r = -errno;
    if (r)
        unlinkat(root, tmp, 0);
    return r;
}

static void discard(int root, const BlockId *id)
{
    char path[34], dir[4];
    block_path(id, path);
    memcpy(dir, path, 3);
    dir[3] = 0;
    unlinkat(root, path, 0);
    unlinkat(root, dir, AT_REMOVEDIR);      /* only if now empty */
}

/* ======================================================================== */
/* Journal                                                                   */
/* ======================================================================== */

/* magic | u32 count | u32 disk size | u32 news | count * (id | stamp of the block
 * being replaced | new file content) | news * id | SHA-256 of all that
 *
 * "news" are blocks that were written for these changes. Where one of them is
 * missing, the journal belongs to another copy of the volume, and would only
 * damage this one. (Journals of version 1 do not have them.) */
#define JOURNAL_MAGIC   "tuxfs.cryfs.journal;2"
#define JOURNAL_OLD     "tuxfs.cryfs.journal;1"
#define JOURNAL_NAME    "journal"
#define JOURNAL_KEEP    (90 * 24 * 3600)            /* seconds */

typedef struct {
    BlockId  id;
    uint8_t  old[16];           /* stamp of what it replaces */
    uint64_t number;            /* version */
    bool     stored;
} Change;

struct Flush {
    int         root;
    size_t      disk_size;
    const char *journal_path;
    guint       n;
    Change     *change;
    uint8_t    *sealed;         /* n * disk_size: their new contents */
    GArray     *news;           /* BlockId */
    GArray     *doomed;         /* Doomed */
};

static void journal_write(const Flush *f)
{
    g_autofree char *tmp = g_strconcat(f->journal_path, ".tmp", NULL);
    g_autofree char *dir = g_path_get_dirname(f->journal_path);
    uint32_t info[3] = {f->n, (uint32_t)f->disk_size, f->news->len};
    uint8_t digest[32];
    gsize n = sizeof digest;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    FILE *o = fd < 0 ? NULL : fdopen(fd, "w");
    if (!o)
        return;
    GChecksum *sum = g_checksum_new(G_CHECKSUM_SHA256);
#define PUT(p, len) (g_checksum_update(sum, (const guchar *)(p), (gssize)(len)), \
                     fwrite(p, len, 1, o))
    PUT(JOURNAL_MAGIC, sizeof JOURNAL_MAGIC);
    PUT(info, sizeof info);
    for (guint i = 0; i < f->n; i++) {
        PUT(&f->change[i].id, 16);
        PUT(f->change[i].old, 16);
        PUT(f->sealed + i * f->disk_size, f->disk_size);
    }
    if (f->news->len)
        PUT(f->news->data, 16 * (size_t)f->news->len);
#undef PUT
    g_checksum_get_digest(sum, digest, &n);
    g_checksum_free(sum);
    fwrite(digest, sizeof digest, 1, o);
    bool ok = !ferror(o) && !fflush(o) && !fsync(fd);
    ok = !fclose(o) && ok && !rename(tmp, f->journal_path);
    if (!ok) {
        unlink(tmp);
        return;
    }
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d >= 0) {
        fsync(d);
        close(d);
    }
}

typedef struct {
    char          *raw;
    const uint8_t *items;       /* n * (id | old stamp | sealed) */
    const uint8_t *news;
    uint32_t       n, n_news;
} Journal;

static bool journal_load(const BlockStore *s, const char *path, Journal *j)
{
    gsize len, n = 32;
    uint32_t info[3] = {0, 0, 0};
    uint8_t digest[32];
    const size_t magic = sizeof JOURNAL_MAGIC, item = 32 + s->disk_size;
    *j = (Journal){0};
    if (!g_file_get_contents(path, &j->raw, &len, NULL))
        return false;
    const uint8_t *p = (const uint8_t *)j->raw;
    bool old = len >= magic && !memcmp(p, JOURNAL_OLD, magic);
    size_t head = magic + (old ? 8 : 12);
    bool good = len >= head + 32 && (old || !memcmp(p, JOURNAL_MAGIC, magic));
    if (good) {
        memcpy(info, p + magic, old ? 8 : 12);
        good = info[1] == s->disk_size &&
               len == head + info[0] * item + 16 * (size_t)info[2] + 32;
    }
    if (good) {
        GChecksum *sum = g_checksum_new(G_CHECKSUM_SHA256);
        g_checksum_update(sum, p, (gssize)(len - 32));
        g_checksum_get_digest(sum, digest, &n);
        g_checksum_free(sum);
        good = !memcmp(digest, p + len - 32, 32);
    }
    if (!good) {
        g_clear_pointer(&j->raw, g_free);
        return false;
    }
    j->n = info[0];
    j->items = p + head;
    j->n_news = info[2];
    j->news = j->items + info[0] * item;
    return true;
}

/* The stamp of the block file as it is now, zeros if there is none. */
static int stamp_now(int root, const BlockId *id, uint8_t stamp[16])
{
    char path[34];
    memset(stamp, 0, 16);
    block_path(id, path);
    int fd = open_regular(root, path);
    if (fd < 0)
        return fd == -ENOENT ? 0 : fd;
    ssize_t n = pread_full(fd, stamp, 16, HEAD_LEN);
    close(fd);
    return n < 0 ? (int)n : 0;
}

/* Whether the volume is in the middle of just this flush: every block is still the
 * old one or already the new one, and the others it needs are there. Otherwise the
 * volume has moved on without us (a sync program, a backup), or is another copy. */
static int journal_fits(const BlockStore *s, const Journal *j, bool *fits)
{
    int r = 0;
    *fits = true;
    for (uint32_t i = 0; !r && *fits && i < j->n; i++) {
        const uint8_t *e = j->items + i * (32 + s->disk_size);
        uint8_t now[16];
        BlockId id;
        memcpy(&id, e, 16);
        r = stamp_now(s->root, &id, now);
        *fits = !memcmp(now, stamp_of(e + 32), 16) || !memcmp(now, e + 16, 16);
    }
    for (uint32_t i = 0; !r && *fits && i < j->n_news; i++) {
        char path[34];
        BlockId id;
        struct stat st;
        memcpy(&id, j->news + 16 * (size_t)i, 16);
        block_path(&id, path);
        *fits = !fstatat(s->root, path, &st, AT_SYMLINK_NOFOLLOW) &&
                (size_t)st.st_size == s->disk_size;
    }
    return r;
}

/* Finishes what an interrupted flush had begun. */
static int journal_replay(BlockStore *s, const Journal *j)
{
    int r = 0;
    for (uint32_t i = 0; !r && i < j->n; i++) {
        const uint8_t *e = j->items + i * (32 + s->disk_size);
        uint8_t now[16];
        BlockId id;
        memcpy(&id, e, 16);
        r = stamp_now(s->root, &id, now);
        if (!r && memcmp(now, stamp_of(e + 32), 16))
            r = store(s->root, &id, e + 32, s->disk_size, false);
    }
    return r ? r : syncfs(s->root) ? -errno : 0;
}

/* ======================================================================== */
/* Cache                                                                     */
/* ======================================================================== */

static void lru_unlink(Block *b)
{
    b->prev->next = b->next;
    b->next->prev = b->prev;
}

static void lru_append(BlockStore *s, Block *b)
{
    b->next = &s->lru;
    b->prev = s->lru.prev;
    b->prev->next = b;
    s->lru.prev = b;
}

static void block_free(BlockStore *s, Block *b)
{
    lru_unlink(b);
    if (b->dirty)
        s->n_dirty--;
    wipe(b->data, s->payload);
    g_free(b->data);
    g_free(b);
}

static void block_drop(BlockStore *s, Block *b)
{
    g_hash_table_remove(s->cache, &b->id);
    block_free(s, b);
}

/* What must not leave the memory yet. */
static bool needed(const Block *b)
{
    return b->refs || b->dirty || b->busy;
}

/* Called before a block is added. Never drops unwritten data. */
static void make_room(BlockStore *s)
{
    guint n = g_hash_table_size(s->cache);
    for (Block *b = s->lru.next, *next; n >= s->max_cached && b != &s->lru;
         b = next) {
        next = b->next;
        if (!needed(b)) {
            block_drop(s, b);
            n--;
        }
    }
}

static Block *block_add(BlockStore *s, const BlockId *id)
{
    make_room(s);
    Block *b = g_new0(Block, 1);
    b->id = *id;
    b->data = g_malloc0(s->payload);
    b->refs = 1;
    b->loaded = b->used = g_get_monotonic_time();
    lru_append(s, b);
    g_hash_table_insert(s->cache, &b->id, b);
    return b;
}

int blocks_get(BlockStore *s, const BlockId *id, Block **out)
{
    Block *b = g_hash_table_lookup(s->cache, id);
    if (b) {
        b->refs++;
        b->used = g_get_monotonic_time();
        lru_unlink(b);
        lru_append(s, b);
    } else {
        b = block_add(s, id);
        int r = block_read(s, b);
        if (r) {
            block_drop(s, b);
            return r;
        }
    }
    *out = b;
    return 0;
}

/* After using sudo once, folders for blocks can belong to root. New blocks do not
 * have to go there. */
static bool folder_usable(BlockStore *s, const BlockId *id)
{
    guint i = (guint)id->b[0] << 4 | id->b[1] >> 4;
    if (!s->folders[i]) {
        char name[4];
        g_snprintf(name, sizeof name, "%03X", i);
        bool ok = !faccessat(s->root, name, W_OK | X_OK, 0) || errno == ENOENT;
        s->folders[i] = ok ? 1 : 2;
    }
    return s->folders[i] == 1;
}

Block *blocks_new(BlockStore *s)
{
    BlockId id;
    int tries = 0;
    do
        random_bytes(&id, sizeof id);
    while (!folder_usable(s, &id) && ++tries < 100);
    Block *b = block_add(s, &id);
    b->fresh = true;
    blocks_dirty(s, b);
    return b;
}

void blocks_put(BlockStore *s, Block *b)
{
    if (b)
        b->refs--;
}

void blocks_dirty(BlockStore *s, Block *b)
{
    if (!b->dirty) {
        b->dirty = true;
        s->n_dirty++;
    }
}

/* As if it had just been read, but without looking at what is there. */
Block *blocks_blank(BlockStore *s, const BlockId *id)
{
    Block *b = g_hash_table_lookup(s->cache, id);
    if (b) {
        b->refs++;
        memset(b->data, 0, s->payload);
    } else {
        b = block_add(s, id);
        stamp_now(s->root, id, b->stamp);
    }
    blocks_dirty(s, b);
    return b;
}

void blocks_delete(BlockStore *s, const BlockId *id, bool expendable)
{
    Block *b = g_hash_table_lookup(s->cache, id);
    bool on_disk = !b || !b->fresh;
    if (b)
        block_drop(s, b);
    if (on_disk) {
        Doomed d = {*id, expendable};
        g_array_append_val(s->doomed, d);
    }
}

/* ======================================================================== */
/* Writing                                                                   */
/* ======================================================================== */

int blocks_write_new(BlockStore *s)
{
    for (Block *b = s->lru.next; s->n_dirty && b != &s->lru; b = b->next) {
        if (!b->dirty || !b->fresh)
            continue;
        uint64_t number = block_seal(s, b, s->sealed);
        int r = store(s->root, &b->id, s->sealed, s->disk_size, true);
        if (r)
            return r;
        versions_record(s->versions, &b->id, s->client, number);
        memcpy(b->stamp, stamp_of(s->sealed), sizeof b->stamp);
        b->dirty = b->fresh = false;
        s->n_dirty--;
        s->written += s->disk_size;
        g_array_append_val(s->news, b->id);
    }
    return 0;
}

Flush *blocks_flush_begin(BlockStore *s)
{
    Flush *f = g_new0(Flush, 1);
    g_autoptr(GPtrArray) changed = g_ptr_array_new();
    for (Block *b = s->lru.next; s->n_dirty && b != &s->lru; b = b->next)
        if (b->dirty && !b->fresh)
            g_ptr_array_add(changed, b);
    f->root = s->root;
    f->disk_size = s->disk_size;
    f->journal_path = s->journal_path;
    f->n = changed->len;
    f->change = g_new0(Change, f->n);
    f->sealed = g_malloc(MAX(f->n, 1) * s->disk_size);
    for (guint i = 0; i < f->n; i++) {
        Block *b = changed->pdata[i];
        Change *c = &f->change[i];
        c->id = b->id;
        memcpy(c->old, b->stamp, sizeof c->old);
        c->number = block_seal(s, b, f->sealed + i * s->disk_size);
        /* From here on, changes to it are for the next flush. */
        b->dirty = false;
        s->n_dirty--;
        b->busy = true;
    }
    f->doomed = s->doomed;
    s->doomed = g_array_new(FALSE, FALSE, sizeof(Doomed));
    f->news = g_array_new(FALSE, FALSE, sizeof(BlockId));
    if (f->n) {
        /* Those deleted again are in no tree anymore. */
        g_autoptr(GHashTable) gone = g_hash_table_new(id_hash, id_equal_g);
        for (guint i = 0; i < f->doomed->len; i++)
            g_hash_table_add(gone, &g_array_index(f->doomed, Doomed, i).id);
        for (guint i = 0; i < s->news->len; i++) {
            const BlockId *id = &g_array_index(s->news, BlockId, i);
            if (!g_hash_table_contains(gone, id))
                g_array_append_val(f->news, *id);
        }
        g_array_set_size(s->news, 0);
    }
    return f;
}

/* When the disk is full, blocks of deleted items make room at once. Should the power
 * fail now, these items are still listed, but cannot be read: no loss. */
static bool make_space(Flush *f)
{
    bool some = false;
    for (guint i = 0; i < f->doomed->len; i++) {
        Doomed *d = &g_array_index(f->doomed, Doomed, i);
        if (d->expendable && !d->gone) {
            discard(f->root, &d->id);
            d->gone = some = true;
        }
    }
    return some;
}

int blocks_flush_run(Flush *f)
{
    int r = 0;
    /* What is new has to be on the disk before anything there refers to it. */
    if (f->news->len && syncfs(f->root))
        return -errno;
    /* Without a journal (is the disk full?) it goes on as CryFS does. */
    if (f->n > 1 && f->journal_path)
        journal_write(f);
    for (guint i = 0; !r && i < f->n; i++) {
        Change *c = &f->change[i];
        const uint8_t *data = f->sealed + i * f->disk_size;
        r = store(f->root, &c->id, data, f->disk_size, false);
        if ((r == -ENOSPC || r == -EDQUOT) && make_space(f))
            r = store(f->root, &c->id, data, f->disk_size, false);
        c->stored = !r;
    }
    if (!r && f->n && syncfs(f->root))
        r = -errno;
    if (r)
        return r;               /* and the journal stays, to finish this */
    if (f->journal_path)
        unlink(f->journal_path);
    for (guint i = 0; i < f->doomed->len; i++) {
        const Doomed *d = &g_array_index(f->doomed, Doomed, i);
        if (!d->gone)
            discard(f->root, &d->id);
    }
    return 0;
}

void blocks_flush_end(BlockStore *s, Flush *f, int r)
{
    for (guint i = 0; i < f->n; i++) {
        const Change *c = &f->change[i];
        Block *b = g_hash_table_lookup(s->cache, &c->id);
        if (c->stored)
            versions_record(s->versions, &c->id, s->client, c->number);
        if (!b)
            continue;           /* deleted meanwhile */
        b->busy = false;
        if (c->stored)
            memcpy(b->stamp, stamp_of(f->sealed + i * s->disk_size), sizeof b->stamp);
        if (r)
            blocks_dirty(s, b);
    }
    for (guint i = 0; i < f->doomed->len; i++) {
        const Doomed *d = &g_array_index(f->doomed, Doomed, i);
        if (!r || d->gone)
            versions_set_latest(s->versions, &d->id, 0);
        else
            g_array_append_val(s->doomed, *d);
    }
    if (r)
        g_array_append_vals(s->news, f->news->data, f->news->len);
    g_array_unref(f->news);
    g_array_unref(f->doomed);
    g_free(f->change);
    g_free(f->sealed);
    g_free(f);
}

/* Lets go of blocks after a few seconds: another device may be syncing changes
 * into the volume, and decrypted data should not linger. */
void blocks_expire(BlockStore *s, gint64 now)
{
    for (Block *b = s->lru.next, *next; b != &s->lru; b = next) {
        next = b->next;
        if (!needed(b) && (now - b->used > MAX_IDLE || now - b->loaded > MAX_AGE))
            block_drop(s, b);
    }
}

void blocks_forget_versions(BlockStore *s)
{
    versions_free(s->versions);
    s->versions = versions_new(0);
    s->versions->changed = true;
    versions_save(s->versions, s->versions_path);
}

/* Shows the volume as it will be once this journal is worked off, without writing. */
static void journal_overlay(BlockStore *s, const Journal *j)
{
    for (uint32_t i = 0; i < j->n; i++) {
        const uint8_t *e = j->items + i * (32 + s->disk_size);
        BlockId id;
        memcpy(&id, e, 16);
        if (!sealer_open(s->sealer, NULL, 0, e + 32 + HEAD_LEN, s->disk_size - HEAD_LEN,
                         s->plain) || memcmp(s->plain + 2, &id, 16))
            continue;
        Block *b = block_add(s, &id);
        memcpy(b->data, s->plain + META_LEN, s->payload);
        b->refs = 0;
        b->busy = true;         /* never to be read from the disk */
    }
}

/* Journals that do not fit are kept for a while: the volume they belong to may be on
 * a drive that is not connected, with only a copy of it opened now. */
static int journals_apply(BlockStore *s, const char *state_dir)
{
    GDir *d = state_dir ? g_dir_open(state_dir, 0, NULL) : NULL;
    int r = 0;
    for (const char *name; !r && d && (name = g_dir_read_name(d));) {
        g_autofree char *path = g_build_filename(state_dir, name, NULL);
        Journal j;
        struct stat st;
        bool fits = false;
        if (!g_str_has_prefix(name, JOURNAL_NAME) || stat(path, &st))
            continue;
        bool usable = !g_str_has_suffix(name, ".tmp") && journal_load(s, path, &j);
        if (usable) {
            r = journal_fits(s, &j, &fits);
            if (!r && fits && s->v->read_only)
                journal_overlay(s, &j);
            else if (!r && fits)
                r = journal_replay(s, &j);
            g_free(j.raw);
        }
        if (!r && !s->v->read_only &&
            (fits || !usable || time(NULL) - st.st_mtime > JOURNAL_KEEP))
            unlink(path);
    }
    if (d)
        g_dir_close(d);
    return r;
}

/* CryFS is not made for two at the same time: each would write over the other's changes
 * to the same folders. This keeps out others of the same user on this computer. */
static bool alone(const char *state_dir, int *fd, GError **error)
{
    g_autofree char *path = g_build_filename(state_dir, "lock", NULL);
    *fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (*fd < 0 || !flock(*fd, LOCK_EX | LOCK_NB) || errno != EWOULDBLOCK)
        return true;
    close(*fd);
    *fd = -1;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY,
                        "This vault is already open, maybe in another session of yours. "
                        "Opening it twice would damage it. For reading only, it can be "
                        "opened again.");
    return false;
}

BlockStore *blocks_open(Vault *v, int root, const CryConfig *c, uint32_t client,
                        const char *state_dir, GError **error)
{
    const CryCipher *ci = c->cipher;
    int lock = -1;
    if (state_dir && !v->read_only && !alone(state_dir, &lock, error))
        return NULL;
    g_autofree char *versions =
        state_dir ? g_build_filename(state_dir, "versions", NULL) : NULL;
    Versions *t = versions_load(versions);
    if (!t) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    "The record of known block versions is damaged. Delete %s "
                    "to start a new one.", versions);
        if (lock >= 0)
            close(lock);
        return NULL;
    }
    BlockStore *s = g_new0(BlockStore, 1);
    s->v = v;
    s->lock_fd = lock;
    s->root = root;
    s->client = client;
    s->versions = t;
    s->versions_path = g_steal_pointer(&versions);
    /* One of its own, as there may be another one that is still needed. */
    if (state_dir)
        s->journal_path = g_strdup_printf("%s/" JOURNAL_NAME "-%08x%08x", state_dir,
                                          g_random_int(), g_random_int());
    s->sealer = sealer_new(ci->kind, ci->bc, c->key, ci->key_len, ci->iv_len);
    s->disk_size = c->block_size;
    s->payload = c->block_size - DISK_HEADER_LEN - SEAL_HEADER_LEN -
                 sealer_overhead(s->sealer) - META_LEN;
    s->plain = g_malloc(c->block_size);
    s->sealed = g_malloc(c->block_size + 1);
    s->cache = g_hash_table_new(id_hash, id_equal_g);
    s->lru.next = s->lru.prev = &s->lru;
    s->doomed = g_array_new(FALSE, FALSE, sizeof(Doomed));
    s->news = g_array_new(FALSE, FALSE, sizeof(BlockId));
    s->max_cached = MAX(32, (guint)(CACHE_BYTES / s->disk_size));
    s->max_dirty = MAX(8, (guint)(DIRTY_BYTES / s->disk_size));
    int r = journals_apply(s, state_dir);
    if (r) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(-r),
                    "Changes from last time could not be completed: %s. Until that "
                    "works, the vault can be opened read-only.", g_strerror(-r));
        blocks_close(s, false);
        return NULL;
    }
    return s;
}

int blocks_close(BlockStore *s, bool save_versions)
{
    int r = save_versions ? versions_save(s->versions, s->versions_path) : 0;
    while (s->lru.next != &s->lru)
        block_free(s, s->lru.next);
    g_hash_table_unref(s->cache);
    g_array_unref(s->doomed);
    g_array_unref(s->news);
    versions_free(s->versions);
    sealer_free(s->sealer);
    wipe(s->plain, s->disk_size);
    g_free(s->plain);
    g_free(s->sealed);
    g_free(s->versions_path);
    g_free(s->journal_path);
    if (s->lock_fd >= 0)
        close(s->lock_fd);
    g_free(s);
    return r;
}
