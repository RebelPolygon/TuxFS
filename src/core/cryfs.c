/* TuxFS - CryFS volumes (storage format 0.10, used by CryFS 0.10 to 1.x).
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Written after the format of CryFS (LGPL, github.com/cryfs/cryfs). On top of
 * the block store (cryfs_blocks.c):
 *
 *   tree       A blob is a tree of blocks named by its root block. Node: u16 0,
 *              u8 unused, u8 depth, u32 count, payload. In a leaf (depth 0)
 *              count is the number of bytes, elsewhere of 16-byte child ids.
 *              Every node but the rightmost ones is full, so an offset leads
 *              straight to its leaf. The root keeps its id for life.
 *   blob       u16 1, u8 type, 16-byte id of the parent directory, content.
 *   directory  Entries sorted by blob id: u8 type, u32 mode, uid, gid, three
 *              times (u64 s, u32 ns: access, modification, change), name, id.
 *
 * One lock covers a volume. Changes gather in memory and are written about a
 * second later, or on sync, or when the volume is locked. If that fails, they
 * stay in memory, and nothing more is accepted before it works again. */
#define _GNU_SOURCE
#include "cryfs.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define NODE_HEADER     8
#define BLOB_HEADER     19
#define MAX_DEPTH       10
#define WRITE_DELAY     G_USEC_PER_SEC
#define MAX_WRITE_DELAY (20 * G_USEC_PER_SEC)
#define RETRY_DELAY     G_USEC_PER_SEC
#define SPACE_AGE       (G_USEC_PER_SEC / 4)
#define RESERVE         (1u << 20)          /* for directories, on a full disk */
#define LITTLE_SPACE    (64u << 20)
#define GROW_STEP       (8u << 20)
#define DIR_IDLE        (2 * G_USEC_PER_SEC)
#define DIR_AGE         (5 * G_USEC_PER_SEC)

enum { T_DIR = 0, T_FILE = 1, T_SYMLINK = 2 };

static const mode_t type_bits[] = {S_IFDIR, S_IFREG, S_IFLNK};

typedef struct {
    uint8_t  type;
    uint32_t mode, uid, gid;
    struct timespec at, mt, ct;
    BlockId  id;
    char     name[];
} Entry;

typedef struct {
    BlockId     id, parent;
    GPtrArray  *entries;        /* Entry*, sorted by id; owns them */
    GHashTable *by_name;        /* Entry.name -> Entry* */
    bool        dirty;
    gint64      loaded, used;
} Dir;

/* State shared by all handles on one file. */
typedef struct {
    BlockId  id, parent;
    guint    refs;
    uint64_t size;
    bool     unlinked;
    Entry   *orphan;            /* what the entry was, once unlinked */
} OpenBlob;

typedef struct {
    VaultFile base;
    OpenBlob *blob;
    bool      wrote;
} CryFile;

/* An item that moved to another directory. Its blob names that directory too;
 * the change waits for the flush, to be part of the same transaction. */
typedef struct {
    BlockId id, parent;
} Moved;

typedef struct {
    Vault       base;
    int         root_fd;
    BlockId     root;
    BlockStore *bs;
    uint32_t    leaf_cap;       /* bytes per leaf */
    uint32_t    fanout;         /* children per inner node */
    GMutex      lock;
    GHashTable *dirs;           /* BlockId* -> Dir* */
    GHashTable *open;           /* BlockId* -> OpenBlob* */
    GHashTable *moved;          /* Moved* set, by id */
    gint64      dirty_since;    /* 0 = everything is written, or on its way */
    bool        flushing;       /* one is on its way */
    GCond       flushed;
    gint64      next_flush;     /* not before that, if nobody asks for it */
    gint64      failed;         /* when writing failed last; 0: it works */
    uint64_t    space;          /* free on the disk at space_time */
    gint64      space_time;
    uint64_t    space_written;  /* bs->written at that time */
    GThread    *timer;
    GCond       wake;
    bool        stop;
} Cry;

/* ======================================================================== */
/* Trees                                                                     */
/* ======================================================================== */

static int node_depth(const Block *b)
{
    return b->data[3];
}

static uint32_t node_count(const Block *b)
{
    uint32_t n;
    memcpy(&n, b->data + 4, 4);
    return GUINT32_FROM_LE(n);
}

static void node_set(Cry *c, Block *b, int depth, uint32_t count)
{
    count = GUINT32_TO_LE(count);
    b->data[3] = (uint8_t)depth;
    memcpy(b->data + 4, &count, 4);
    blocks_dirty(c->bs, b);
}

static BlockId node_child(const Block *b, uint32_t i)
{
    BlockId id;
    memcpy(&id, b->data + NODE_HEADER + 16 * (size_t)i, 16);
    return id;
}

static void node_set_child(Cry *c, Block *b, uint32_t i, const BlockId *id)
{
    memcpy(b->data + NODE_HEADER + 16 * (size_t)i, id, 16);
    blocks_dirty(c->bs, b);
}

/* depth: what the node has to be, or -1 for a root. */
static int node_get(Cry *c, const BlockId *id, int depth, Block **out)
{
    int r = blocks_get(c->bs, id, out);
    if (r)
        return r;
    Block *b = *out;
    int d = node_depth(b);
    uint32_t n = node_count(b);
    if (b->data[0] || b->data[1] || (depth >= 0 ? d != depth : d > MAX_DEPTH) ||
        (d ? n < 1 || n > c->fanout : n > c->leaf_cap)) {
        g_autofree char *hex = hex_encode(id->b, 16, true);
        vault_report_damage(&c->base, "Block %s is not the kind of node it "
                            "should be", hex);
        blocks_put(c->bs, b);
        return -EIO;
    }
    return 0;
}

/* Leaves in a full tree of this depth. */
static uint64_t full_leaves(const Cry *c, int depth)
{
    uint64_t n = 1;
    while (depth-- > 0) {
        if (n > UINT64_MAX / c->fanout)
            return UINT64_MAX;
        n *= c->fanout;
    }
    return n;
}

static uint64_t leaf_count(const Cry *c, uint64_t size)
{
    return size ? (size - 1) / c->leaf_cap + 1 : 1;
}

static int tree_size(Cry *c, const BlockId *root, uint64_t *size)
{
    BlockId id = *root;
    uint64_t leaves = 0;
    for (int depth = -1;; depth--) {
        Block *b;
        int r = node_get(c, &id, depth, &b);
        if (r)
            return r;
        uint32_t n = node_count(b);
        depth = node_depth(b);
        if (depth == 0) {
            *size = leaves * c->leaf_cap + n;
            blocks_put(c->bs, b);
            return 0;
        }
        leaves += (n - 1) * full_leaves(c, depth - 1);
        id = node_child(b, n - 1);
        blocks_put(c->bs, b);
    }
}

static int tree_leaf(Cry *c, const BlockId *root, uint64_t index, Block **out)
{
    BlockId id = *root;
    for (int depth = -1;; depth--) {
        Block *b;
        int r = node_get(c, &id, depth, &b);
        if (r)
            return r;
        depth = node_depth(b);
        uint64_t per = depth ? full_leaves(c, depth - 1) : 0;
        if (!depth && !index) {
            *out = b;
            return 0;
        }
        bool ok = depth && index / per < node_count(b);
        if (ok) {
            id = node_child(b, (uint32_t)(index / per));
            index %= per;
        }
        blocks_put(c->bs, b);
        if (!ok)
            return -EIO;
    }
}

/* The range has to lie within the tree. */
static int tree_read(Cry *c, const BlockId *root, void *buf, size_t n,
                     uint64_t off)
{
    uint8_t *dst = buf;
    while (n) {
        size_t skip = off % c->leaf_cap, take = MIN(n, c->leaf_cap - skip);
        Block *b;
        int r = tree_leaf(c, root, off / c->leaf_cap, &b);
        if (r)
            return r;
        bool ok = node_count(b) >= skip + take;
        if (ok)
            memcpy(dst, b->data + NODE_HEADER + skip, take);
        blocks_put(c->bs, b);
        if (!ok)
            return -EIO;
        dst += take;
        off += take;
        n -= take;
    }
    return 0;
}

static int tree_write(Cry *c, const BlockId *root, const void *buf, size_t n,
                      uint64_t off)
{
    const uint8_t *src = buf;
    while (n) {
        size_t skip = off % c->leaf_cap, take = MIN(n, c->leaf_cap - skip);
        Block *b;
        int r = tree_leaf(c, root, off / c->leaf_cap, &b);
        if (r)
            return r;
        bool ok = node_count(b) >= skip + take;
        /* Rewriting a directory mostly leaves blocks as they were. */
        if (ok && memcmp(b->data + NODE_HEADER + skip, src, take)) {
            memcpy(b->data + NODE_HEADER + skip, src, take);
            blocks_dirty(c->bs, b);
        }
        blocks_put(c->bs, b);
        if (!ok)
            return -EIO;
        src += take;
        off += take;
        n -= take;
    }
    return 0;
}

static int tree_append_leaf(Cry *c, const BlockId *root_id, uint32_t bytes)
{
    Block *path[MAX_DEPTH + 1];
    int n = 0, r = node_get(c, root_id, -1, &path[0]);
    if (r)
        return r;
    while (node_depth(path[n]) > 1) {
        BlockId id = node_child(path[n], node_count(path[n]) - 1);
        r = node_get(c, &id, node_depth(path[n]) - 1, &path[n + 1]);
        if (r)
            goto out;
        n++;
    }
    int at = n;
    while (at >= 0 && (!node_depth(path[at]) ||
                       node_count(path[at]) == c->fanout))
        at--;
    Block *root = path[0];
    if (at < 0) {
        /* Full: move the root's content one level down. */
        int depth = node_depth(root);
        if (depth == MAX_DEPTH) {
            r = -EFBIG;
            goto out;
        }
        Block *copy = blocks_new(c->bs);
        memcpy(copy->data, root->data, c->bs->payload);
        memset(root->data, 0, c->bs->payload);
        node_set(c, root, depth + 1, 1);
        node_set_child(c, root, 0, &copy->id);
        blocks_put(c->bs, copy);
        at = 0;
    }
    Block *b = blocks_new(c->bs);
    node_set(c, b, 0, bytes);
    BlockId id = b->id;
    blocks_put(c->bs, b);
    for (int depth = 1; depth < node_depth(path[at]); depth++) {
        b = blocks_new(c->bs);
        node_set(c, b, depth, 1);
        node_set_child(c, b, 0, &id);
        id = b->id;
        blocks_put(c->bs, b);
    }
    uint32_t count = node_count(path[at]);
    node_set(c, path[at], node_depth(path[at]), count + 1);
    node_set_child(c, path[at], count, &id);
out:
    while (n >= 0)
        blocks_put(c->bs, path[n--]);
    return r;
}

/* Whatever refers to the subtree has to be changed first. Damaged parts are
 * skipped: being unable to delete them would help nobody. whole: a deleted item, not
 * just the end of one. */
static void tree_delete(Cry *c, const BlockId *id, int depth, bool whole)
{
    g_autofree BlockId *children = NULL;
    uint32_t n = 0;
    Block *b;
    if (depth && !node_get(c, id, depth, &b)) {
        depth = node_depth(b);
        if (depth) {
            n = node_count(b);
            children = g_memdup2(b->data + NODE_HEADER, 16 * (size_t)n);
        }
        blocks_put(c->bs, b);
    }
    blocks_delete(c->bs, id, whole);
    for (uint32_t i = 0; i < n; i++)
        tree_delete(c, &children[i], depth - 1, whole);
}

static int tree_grow(Cry *c, const BlockId *root, uint64_t from, uint64_t to)
{
    uint64_t have = leaf_count(c, from), want = leaf_count(c, to);
    uint32_t tail = (uint32_t)(to - (want - 1) * c->leaf_cap);
    Block *b;
    int r = tree_leaf(c, root, have - 1, &b);
    if (r)
        return r;
    uint32_t old = node_count(b), size = have == want ? tail : c->leaf_cap;
    if (size > old) {
        memset(b->data + NODE_HEADER + old, 0, size - old);
        node_set(c, b, 0, size);
    }
    blocks_put(c->bs, b);
    while (!r && have++ < want)
        r = tree_append_leaf(c, root, have == want ? tail : c->leaf_cap);
    return r;
}

typedef struct {
    BlockId id;
    int     depth;
} Subtree;

static int tree_shrink(Cry *c, const BlockId *root, uint64_t to)
{
    uint64_t keep = leaf_count(c, to);
    uint32_t tail = (uint32_t)(to - (keep - 1) * c->leaf_cap);
    g_autoptr(GArray) cut = g_array_new(FALSE, FALSE, sizeof(Subtree));
    Block *b;
    int r = node_get(c, root, -1, &b);
    while (!r && node_depth(b) > 0) {
        int depth = node_depth(b);
        uint64_t per = full_leaves(c, depth - 1);
        uint32_t need = (uint32_t)((keep - 1) / per + 1), n = node_count(b);
        for (uint32_t i = need; i < n; i++) {
            Subtree s = {node_child(b, i), depth - 1};
            g_array_append_val(cut, s);
        }
        if (need < n) {
            memset(b->data + NODE_HEADER + 16 * (size_t)need, 0,
                   16 * (size_t)(n - need));
            node_set(c, b, depth, need);
        }
        keep -= (need - 1) * per;
        BlockId next = node_child(b, need - 1);
        blocks_put(c->bs, b);
        r = node_get(c, &next, depth - 1, &b);
    }
    if (!r) {
        uint32_t n = node_count(b);
        if (tail < n)
            memset(b->data + NODE_HEADER + tail, 0, n - tail);
        if (tail != n)
            node_set(c, b, 0, tail);
        blocks_put(c->bs, b);
        r = node_get(c, root, -1, &b);
    }
    if (r)
        return r;
    /* A root with a single child takes that child's place. */
    while (node_depth(b) > 0 && node_count(b) == 1) {
        BlockId id = node_child(b, 0);
        Block *child;
        if ((r = node_get(c, &id, node_depth(b) - 1, &child)))
            break;
        memcpy(b->data, child->data, c->bs->payload);
        blocks_dirty(c->bs, b);
        blocks_put(c->bs, child);
        blocks_delete(c->bs, &id, false);
    }
    blocks_put(c->bs, b);
    for (guint i = 0; i < cut->len; i++) {
        Subtree *s = &g_array_index(cut, Subtree, i);
        tree_delete(c, &s->id, s->depth, false);
    }
    return r;
}

static int tree_resize(Cry *c, const BlockId *root, uint64_t from, uint64_t to)
{
    return to > from   ? tree_grow(c, root, from, to)
           : to < from ? tree_shrink(c, root, to)
                       : 0;
}

/* ======================================================================== */
/* Blobs                                                                     */
/* ======================================================================== */

static BlockId blob_new(Cry *c, uint8_t type, const BlockId *parent)
{
    Block *b = blocks_new(c->bs);
    uint8_t *h = b->data + NODE_HEADER;
    node_set(c, b, 0, BLOB_HEADER);
    h[0] = 1;
    h[2] = type;
    memcpy(h + 3, parent, 16);
    BlockId id = b->id;
    blocks_put(c->bs, b);
    return id;
}

/* size excludes the header. type and parent may be NULL. */
static int blob_info(Cry *c, const BlockId *id, uint8_t *type, BlockId *parent,
                     uint64_t *size)
{
    uint8_t h[BLOB_HEADER];
    uint64_t total;
    int r = tree_size(c, id, &total);
    if (!r)
        r = total < BLOB_HEADER ? -EIO : tree_read(c, id, h, sizeof h, 0);
    if (r)
        return r;
    if (h[0] != 1 || h[1] || h[2] > T_SYMLINK) {
        g_autofree char *hex = hex_encode(id->b, 16, true);
        vault_report_damage(&c->base, "Item %s has an unknown format", hex);
        return -EIO;
    }
    if (type)
        *type = h[2];
    if (parent)
        memcpy(parent, h + 3, 16);
    *size = total - BLOB_HEADER;
    return 0;
}

/* ---- writing ------------------------------------------------------------- */

static int dir_save(Cry *c, Dir *d);

/* Writes everything that has changed. Meanwhile the lock is given back, so that
 * nobody has to wait for the disk who does not need it: afterwards, directories and
 * their entries may have gone from memory. */
static int flush_all(Cry *c)
{
    GHashTableIter it;
    Dir *d;
    Moved *m;
    int r = 0;
    while (c->flushing)
        g_cond_wait(&c->flushed, &c->lock);
    if (!c->dirty_since)
        return 0;
    c->flushing = true;
    c->dirty_since = 0;
    /* Items that cannot be read cannot learn where they are now. They are no worse
     * off for it, and must not keep the rest from being written. */
    g_hash_table_iter_init(&it, c->moved);
    while (g_hash_table_iter_next(&it, NULL, (gpointer *)&m))
        tree_write(c, &m->id, &m->parent, 16, 3);
    g_hash_table_remove_all(c->moved);
    /* Saving a directory loads blocks but no directories, so iterating is safe. */
    g_hash_table_iter_init(&it, c->dirs);
    while (!r && g_hash_table_iter_next(&it, NULL, (gpointer *)&d))
        if (d->dirty)
            r = dir_save(c, d);
    if (!r)
        r = blocks_write_new(c->bs);
    if (!r) {
        Flush *f = blocks_flush_begin(c->bs);
        g_mutex_unlock(&c->lock);
        r = blocks_flush_run(f);
        g_mutex_lock(&c->lock);
        blocks_flush_end(c->bs, f, r);
    }
    gint64 now = g_get_monotonic_time();
    if (r && !c->dirty_since)
        c->dirty_since = now;
    c->failed = r ? now : 0;
    c->space_time = 0;                          /* it may have changed */
    __atomic_store_n(&c->base.unwritten, r, __ATOMIC_RELAXED);
    c->flushing = false;
    g_cond_broadcast(&c->flushed);
    return r;
}

/* Free space, less what still waits in memory. */
static uint64_t space_left(Cry *c)
{
    gint64 now = g_get_monotonic_time();
    uint64_t pending = (uint64_t)c->bs->n_dirty * c->bs->disk_size;
    struct statvfs st;
    if (!c->space_time || now - c->space_time > SPACE_AGE) {
        bool known = !fstatvfs(c->root_fd, &st) && st.f_blocks;
        c->space = known ? (uint64_t)st.f_bavail * st.f_frsize : UINT64_MAX / 2;
        c->space_time = now;
        c->space_written = c->bs->written;
    }
    pending += c->bs->written - c->space_written;
    return c->space > pending ? c->space - pending : 0;
}

/* To be called before anything is added, before looking for directories, as it may
 * give back the lock. bytes: how much the content grows. */
static int prepare(Cry *c, uint64_t bytes)
{
    if (c->failed && g_get_monotonic_time() - c->failed < RETRY_DELAY)
        return c->base.unwritten ? c->base.unwritten : -EIO;
    int r = c->failed ? flush_all(c) : 0;
    /* Whoever writes should hear of a full disk, and hear of it in time: what is on
     * the disk already needs a little more, for the directories it is in. */
    uint64_t reserve = MAX(RESERVE, 8 * (uint64_t)c->bs->disk_size);
    if (!r && space_left(c) < bytes + reserve)
        r = -ENOSPC;
    /* Nothing should pile up in memory. */
    if (!r && c->bs->n_dirty >= c->bs->max_dirty)
        r = blocks_write_new(c->bs);
    if (!r && c->bs->n_dirty >= c->bs->max_dirty)
        r = flush_all(c);
    return r;
}

static void changed(Cry *c)
{
    if (!c->dirty_since)
        c->dirty_since = g_get_monotonic_time();
}

/* ======================================================================== */
/* Directories                                                               */
/* ======================================================================== */

static struct timespec now_ts(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return t;
}

static void dir_free(gpointer p)
{
    Dir *d = p;
    g_hash_table_unref(d->by_name);
    g_ptr_array_unref(d->entries);
    g_free(d);
}

static Entry *entry_new(uint8_t type, mode_t perm, const BlockId *id,
                        const char *name, size_t name_len)
{
    Entry *e = g_malloc0(sizeof *e + name_len + 1);
    e->type = type;
    e->mode = type_bits[type] | (perm & 07777);
    e->uid = getuid();
    e->gid = getgid();
    e->at = e->mt = e->ct = now_ts();
    e->id = *id;
    memcpy(e->name, name, name_len);
    return e;
}

static Entry *entry_copy(const Entry *e, const char *name)
{
    Entry *n = entry_new(e->type, e->mode, &e->id, name, strlen(name));
    n->uid = e->uid;
    n->gid = e->gid;
    n->at = e->at;
    n->mt = e->mt;
    n->ct = e->ct;
    return n;
}

static int by_id(gconstpointer a, gconstpointer b)
{
    return memcmp(&(*(Entry *const *)a)->id, &(*(Entry *const *)b)->id, 16);
}

/* Index of the first entry whose id is not below id. */
static guint dir_position(const Dir *d, const BlockId *id)
{
    guint lo = 0, hi = d->entries->len;
    while (lo < hi) {
        guint mid = (lo + hi) / 2;
        const Entry *e = d->entries->pdata[mid];
        if (memcmp(&e->id, id, 16) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static Entry *dir_find_id(const Dir *d, const BlockId *id)
{
    guint i = dir_position(d, id);
    Entry *e = i < d->entries->len ? d->entries->pdata[i] : NULL;
    return e && id_equal(&e->id, id) ? e : NULL;
}

static uint32_t take_u32(const uint8_t **p)
{
    uint32_t v;
    memcpy(&v, *p, 4);
    *p += 4;
    return GUINT32_FROM_LE(v);
}

static struct timespec take_time(const uint8_t **p)
{
    uint64_t s;
    memcpy(&s, *p, 8);
    *p += 8;
    uint32_t ns = take_u32(p);
    return (struct timespec){(time_t)GUINT64_FROM_LE(s), MIN(ns, 999999999)};
}

static bool dir_parse(Dir *d, const uint8_t *p, size_t len)
{
    const uint8_t *end = p + len;
    while (p < end) {
        if (end - p < 1 + 12 + 36 + 2 + 16)
            return false;
        const uint8_t *q = p + 49;
        const uint8_t *nul = memchr(q, 0, (size_t)(end - q) - 16);
        if (!nul || nul == q || *p > T_SYMLINK || memchr(q, '/', (size_t)(nul - q)))
            return false;
        BlockId id;
        memcpy(&id, nul + 1, 16);
        Entry *e = entry_new(*p, 0, &id, (const char *)q, (size_t)(nul - q));
        p++;
        e->mode = type_bits[e->type] | (take_u32(&p) & 07777);
        e->uid = take_u32(&p);
        e->gid = take_u32(&p);
        e->at = take_time(&p);
        e->mt = take_time(&p);
        e->ct = take_time(&p);
        p = nul + 17;
        g_ptr_array_add(d->entries, e);
        g_hash_table_insert(d->by_name, e->name, e);
        if (g_str_equal(e->name, ".") || g_str_equal(e->name, ".."))
            return false;
    }
    return true;
}

/* The result stays valid until the lock is released. */
static int dir_get(Cry *c, const BlockId *id, Dir **out)
{
    Dir *d = g_hash_table_lookup(c->dirs, id);
    gint64 now = g_get_monotonic_time();
    if (d) {
        d->used = now;
        *out = d;
        return 0;
    }
    uint64_t size;
    uint8_t type;
    BlockId parent;
    int r = blob_info(c, id, &type, &parent, &size);
    if (r)
        return r;
    if (type != T_DIR)
        return -ENOTDIR;
    g_autofree uint8_t *buf = g_try_malloc(size + 1);
    if (!buf)
        return -ENOMEM;
    if ((r = tree_read(c, id, buf, size, BLOB_HEADER)))
        return r;
    const Moved *m = g_hash_table_lookup(c->moved, id);
    d = g_new0(Dir, 1);
    d->id = *id;
    d->parent = m ? m->parent : parent;
    d->entries = g_ptr_array_new_with_free_func(g_free);
    d->by_name = g_hash_table_new(g_str_hash, g_str_equal);
    d->loaded = d->used = now;
    if (!dir_parse(d, buf, size)) {
        g_autofree char *hex = hex_encode(id->b, 16, true);
        vault_report_damage(&c->base, "The folder in block %s is damaged", hex);
        dir_free(d);
        return -EIO;
    }
    g_ptr_array_sort(d->entries, by_id);
    g_hash_table_insert(c->dirs, &d->id, d);
    *out = d;
    return 0;
}

static void put_u32(GByteArray *a, uint32_t v)
{
    v = GUINT32_TO_LE(v);
    g_byte_array_append(a, (guint8 *)&v, 4);
}

static void put_time(GByteArray *a, struct timespec t)
{
    uint64_t s = GUINT64_TO_LE((uint64_t)t.tv_sec);
    g_byte_array_append(a, (guint8 *)&s, 8);
    put_u32(a, (uint32_t)t.tv_nsec);
}

static int dir_save(Cry *c, Dir *d)
{
    g_autoptr(GByteArray) a = g_byte_array_sized_new(d->entries->len * 100 + 1);
    uint64_t old;
    for (guint i = 0; i < d->entries->len; i++) {
        const Entry *e = d->entries->pdata[i];
        g_byte_array_append(a, &e->type, 1);
        put_u32(a, e->mode);
        put_u32(a, e->uid);
        put_u32(a, e->gid);
        put_time(a, e->at);
        put_time(a, e->mt);
        put_time(a, e->ct);
        g_byte_array_append(a, (const guint8 *)e->name,
                            (guint)strlen(e->name) + 1);
        g_byte_array_append(a, e->id.b, 16);
    }
    int r = tree_size(c, &d->id, &old);
    if (!r)
        r = tree_resize(c, &d->id, old, BLOB_HEADER + a->len);
    if (!r)
        r = tree_write(c, &d->id, a->data, a->len, BLOB_HEADER);
    if (r) {
        /* Blocks of it were lost since it was read. All it needs is in memory. */
        uint8_t h[BLOB_HEADER] = {1, 0, T_DIR};
        memcpy(h + 3, &d->parent, 16);
        Block *b = blocks_blank(c->bs, &d->id);
        memcpy(b->data + NODE_HEADER, h, sizeof h);
        node_set(c, b, 0, BLOB_HEADER);
        blocks_put(c->bs, b);
        r = tree_grow(c, &d->id, BLOB_HEADER, BLOB_HEADER + a->len);
        if (!r)
            r = tree_write(c, &d->id, a->data, a->len, BLOB_HEADER);
    }
    if (!r)
        d->dirty = false;
    return r;
}

static void touch_entry(Cry *c, const BlockId *dir, const BlockId *item)
{
    Dir *d;
    Entry *e;
    if (!dir_get(c, dir, &d) && (e = dir_find_id(d, item))) {
        e->mt = e->ct = now_ts();
        d->dirty = true;
        changed(c);
    }
}

/* To be called after every change to the list of entries. */
static void dir_changed(Cry *c, Dir *d)
{
    d->dirty = true;
    changed(c);
    if (!id_equal(&d->id, &c->root))
        touch_entry(c, &d->parent, &d->id);
}

static void dir_add(Cry *c, Dir *d, Entry *e)
{
    g_ptr_array_insert(d->entries, (gint)dir_position(d, &e->id), e);
    g_hash_table_insert(d->by_name, e->name, e);
    dir_changed(c, d);
}

/* Frees e. */
static void dir_remove(Cry *c, Dir *d, Entry *e)
{
    if (g_hash_table_lookup(d->by_name, e->name) == e)
        g_hash_table_remove(d->by_name, e->name);
    g_ptr_array_remove_index(d->entries, dir_position(d, &e->id));
    dir_changed(c, d);
}

/* ======================================================================== */
/* Paths                                                                     */
/* ======================================================================== */

/* Directory at the first len bytes of path. */
static int walk(Cry *c, const char *path, size_t len, Dir **out)
{
    const char *p = path, *end = path + len;
    int r = dir_get(c, &c->root, out);
    while (!r && p < end) {
        p++;                                    /* the slash */
        if (p >= end)
            break;
        const char *slash = memchr(p, '/', (size_t)(end - p));
        g_autofree char *name =
            g_strndup(p, (size_t)((slash ? slash : end) - p));
        Entry *e = g_hash_table_lookup((*out)->by_name, name);
        if (!e)
            return -ENOENT;
        if (e->type != T_DIR)
            return -ENOTDIR;
        BlockId id = e->id;
        r = dir_get(c, &id, out);
        p += strlen(name);
    }
    return r;
}

/* Finds the directory an item is in. *e is NULL if the item does not exist. */
static int locate(Cry *c, const char *path, Dir **dir, Entry **e,
                  const char **name)
{
    *name = vault_path_name(path);
    int r = walk(c, path, (size_t)(*name - path) - 1, dir);
    if (r)
        return r;
    if (strlen(*name) > 255)
        return -ENAMETOOLONG;
    *e = g_hash_table_lookup((*dir)->by_name, *name);
    return 0;
}

static int locate_existing(Cry *c, const char *path, Dir **dir, Entry **e)
{
    const char *name;
    if (!path[1])
        return -EBUSY;          /* callers treat the root themselves */
    int r = locate(c, path, dir, e, &name);
    return r ? r : *e ? 0 : -ENOENT;
}

/* ======================================================================== */
/* Metadata operations                                                       */
/* ======================================================================== */

static uint64_t inode_of(const BlockId *id)
{
    uint64_t n;
    memcpy(&n, id, 8);
    return n ? n : 1;
}

static void fill_stat(const Entry *e, uint64_t size, struct stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_ino = inode_of(&e->id);
    st->st_mode = e->mode;
    st->st_nlink = 1;
    st->st_uid = e->uid;
    st->st_gid = e->gid;
    st->st_size = (off_t)size;
    st->st_blksize = 4096;
    st->st_blocks = (blkcnt_t)((size + 511) / 512);
    st->st_atim = e->at;
    st->st_mtim = e->mt;
    st->st_ctim = e->ct;
}

static int stat_entry(Cry *c, const Entry *e, struct stat *st)
{
    uint64_t size = 4096;
    if (e->type != T_DIR) {
        const OpenBlob *o = g_hash_table_lookup(c->open, &e->id);
        if (o) {
            size = o->size;
        } else {
            int r = blob_info(c, &e->id, NULL, NULL, &size);
            if (r)
                return r;
        }
    }
    fill_stat(e, size, st);
    return 0;
}

static int stat_root(Cry *c, struct stat *st)
{
    struct stat host;
    if (fstat(c->root_fd, &host))
        return -errno;
    memset(st, 0, sizeof *st);
    st->st_ino = inode_of(&c->root);
    st->st_mode = S_IFDIR | 0700;
    st->st_nlink = 1;
    st->st_uid = getuid();
    st->st_gid = getgid();
    st->st_size = 4096;
    st->st_blksize = 4096;
    st->st_atim = host.st_atim;
    st->st_mtim = host.st_mtim;
    st->st_ctim = host.st_ctim;
    return 0;
}

static int cry_stat(Vault *v, const char *path, struct stat *st)
{
    Cry *c = (Cry *)v;
    Dir *d;
    Entry *e;
    g_mutex_lock(&c->lock);
    int r = path[1] ? locate_existing(c, path, &d, &e) : stat_root(c, st);
    if (!r && path[1])
        r = stat_entry(c, e, st);
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_list(Vault *v, const char *path, bool stats, GPtrArray *out)
{
    Cry *c = (Cry *)v;
    Dir *d;
    g_mutex_lock(&c->lock);
    int r = walk(c, path, strlen(path), &d);
    for (guint i = 0; !r && i < d->entries->len; i++) {
        const Entry *e = d->entries->pdata[i];
        VaultEntry *ve = g_new0(VaultEntry, 1);
        ve->name = g_strdup(e->name);
        /* An item whose blob is damaged still has to show up. */
        if (!stats || stat_entry(c, e, &ve->st))
            fill_stat(e, 0, &ve->st);
        g_ptr_array_add(out, ve);
    }
    g_mutex_unlock(&c->lock);
    return r;
}

static int create_item(Cry *c, const char *path, uint8_t type, mode_t mode,
                       const char *content)
{
    Dir *d;
    Entry *e;
    const char *name;
    if (!path[1])
        return -EEXIST;
    int r = locate(c, path, &d, &e, &name);
    if (r || e)
        return r ? r : -EEXIST;
    BlockId id = blob_new(c, type, &d->id);
    if (content) {
        size_t n = strlen(content);
        r = tree_resize(c, &id, BLOB_HEADER, BLOB_HEADER + n);
        if (!r)
            r = tree_write(c, &id, content, n, BLOB_HEADER);
        if (r) {
            tree_delete(c, &id, -1, true);
            return r;
        }
    }
    dir_add(c, d, entry_new(type, mode, &id, name, strlen(name)));
    return 0;
}

static int cry_mkdir(Vault *v, const char *path, mode_t mode)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    int r = prepare(c, 0);
    if (!r)
        r = create_item(c, path, T_DIR, mode, NULL);
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_symlink(Vault *v, const char *target, const char *path)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    int r = prepare(c, 0);
    if (!r)
        r = create_item(c, path, T_SYMLINK, 0777, target);
    g_mutex_unlock(&c->lock);
    return r;
}

/* Deletes the blob of an entry that is gone, or leaves that to the last handle
 * on it. gone is consumed. */
static void dispose(Cry *c, Entry *gone)
{
    OpenBlob *o = g_hash_table_lookup(c->open, &gone->id);
    if (o) {
        o->unlinked = true;
        o->orphan = gone;
        return;
    }
    g_hash_table_remove(c->dirs, &gone->id);
    g_hash_table_remove(c->moved, &gone->id);
    tree_delete(c, &gone->id, -1, true);
    g_free(gone);
}

static int dir_empty(Cry *c, const Entry *e)
{
    Dir *d;
    BlockId id = e->id;
    int r = dir_get(c, &id, &d);
    return r ? r : d->entries->len ? -ENOTEMPTY : 0;
}

static int remove_item(Cry *c, const char *path, bool is_dir)
{
    Dir *d;
    Entry *e;
    int r = locate_existing(c, path, &d, &e);
    if (r)
        return !path[1] && !is_dir ? -EISDIR : r;
    if (is_dir != (e->type == T_DIR))
        return is_dir ? -ENOTDIR : -EISDIR;
    if (is_dir && (r = dir_empty(c, e)))
        return r;
    Entry *gone = entry_copy(e, e->name);
    dir_remove(c, d, e);
    dispose(c, gone);
    return 0;
}

static int cry_rmdir(Vault *v, const char *path)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    int r = remove_item(c, path, true);
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_unlink(Vault *v, const char *path)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    int r = remove_item(c, path, false);
    g_mutex_unlock(&c->lock);
    return r;
}

static int rename_locked(Cry *c, const char *from, const char *to,
                         unsigned flags)
{
    Dir *a, *b;
    Entry *src, *dst;
    const char *name;
    int r = locate(c, from, &a, &src, &name);
    if (!r)
        r = locate(c, to, &b, &dst, &name);
    if (r || !src)
        return r ? r : -ENOENT;
    if (dst) {
        if (flags & RENAME_NOREPLACE)
            return -EEXIST;
        if (src->type == T_DIR && dst->type != T_DIR)
            return -ENOTDIR;
        if (src->type != T_DIR && dst->type == T_DIR)
            return -EISDIR;
        if (dst->type == T_DIR && (r = dir_empty(c, dst)))
            return r;
    }
    Entry *gone = dst ? entry_copy(dst, dst->name) : NULL;
    Entry *moved = entry_copy(src, name);
    BlockId id = src->id;
    moved->ct = now_ts();
    if (dst)
        dir_remove(c, b, dst);
    dir_remove(c, a, src);
    dir_add(c, b, moved);
    if (a != b) {
        Moved *m = g_new(Moved, 1);
        OpenBlob *o = g_hash_table_lookup(c->open, &id);
        Dir *d = g_hash_table_lookup(c->dirs, &id);
        *m = (Moved){id, b->id};
        g_hash_table_replace(c->moved, &m->id, m);
        if (o)
            o->parent = b->id;
        if (d)
            d->parent = b->id;
    }
    if (gone)
        dispose(c, gone);
    return 0;
}

static int cry_rename(Vault *v, const char *from, const char *to,
                      unsigned flags)
{
    Cry *c = (Cry *)v;
    if (flags & ~(unsigned)RENAME_NOREPLACE)
        return -EINVAL;
    g_mutex_lock(&c->lock);
    int r = prepare(c, 0);
    if (!r)
        r = rename_locked(c, from, to, flags);
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_readlink(Vault *v, const char *path, char **target)
{
    Cry *c = (Cry *)v;
    Dir *d;
    Entry *e;
    uint64_t size;
    g_mutex_lock(&c->lock);
    int r = path[1] ? locate_existing(c, path, &d, &e) : -EINVAL;
    if (!r && e->type != T_SYMLINK)
        r = -EINVAL;
    if (!r)
        r = blob_info(c, &e->id, NULL, NULL, &size);
    if (!r && size > 1 << 20)
        r = -EIO;
    if (!r) {
        char *t = g_malloc0(size + 1);
        r = tree_read(c, &e->id, t, size, BLOB_HEADER);
        if (r)
            g_free(t);
        else
            *target = t;
    }
    g_mutex_unlock(&c->lock);
    return r;
}

enum { SET_MODE, SET_OWNER, SET_TIMES };

static int set_attr(Vault *v, const char *path, int what, mode_t mode,
                    uid_t uid, gid_t gid, const struct timespec *ts)
{
    Cry *c = (Cry *)v;
    Dir *d;
    Entry *e;
    if (!path[1])
        return 0;               /* the root has nowhere to keep them */
    g_mutex_lock(&c->lock);
    int r = locate_existing(c, path, &d, &e);
    if (!r && what == SET_MODE && e->type == T_SYMLINK)
        r = -EOPNOTSUPP;
    if (!r) {
        struct timespec now = now_ts();
        if (what == SET_MODE)
            e->mode = type_bits[e->type] | mode;
        if (what == SET_OWNER && uid != (uid_t)-1)
            e->uid = uid;
        if (what == SET_OWNER && gid != (gid_t)-1)
            e->gid = gid;
        if (what == SET_TIMES && ts[0].tv_nsec != UTIME_OMIT)
            e->at = ts[0].tv_nsec == UTIME_NOW ? now : ts[0];
        if (what == SET_TIMES && ts[1].tv_nsec != UTIME_OMIT)
            e->mt = ts[1].tv_nsec == UTIME_NOW ? now : ts[1];
        e->ct = now;
        d->dirty = true;
        changed(c);
    }
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_chmod(Vault *v, const char *path, mode_t mode)
{
    return set_attr(v, path, SET_MODE, mode, 0, 0, NULL);
}

static int cry_chown(Vault *v, const char *path, uid_t uid, gid_t gid)
{
    return set_attr(v, path, SET_OWNER, 0, uid, gid, NULL);
}

static int cry_utimens(Vault *v, const char *path, const struct timespec ts[2])
{
    return set_attr(v, path, SET_TIMES, 0, 0, 0, ts);
}

static int cry_statvfs(Vault *v, struct statvfs *st)
{
    return fstatvfs(((Cry *)v)->root_fd, st) ? -errno : 0;
}

static int cry_sync(Vault *v)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    /* What is on its way has to arrive, too. */
    int r = flush_all(c);
    g_mutex_unlock(&c->lock);
    return r;
}

/* ======================================================================== */
/* Files                                                                     */
/* ======================================================================== */

static int resize_step(Cry *c, OpenBlob *o, uint64_t size)
{
    int r = tree_resize(c, &o->id, BLOB_HEADER + o->size, BLOB_HEADER + size);
    if (r) {
        /* Find out how far it got. */
        uint64_t total;
        if (!tree_size(c, &o->id, &total) && total >= BLOB_HEADER)
            o->size = total - BLOB_HEADER;
        return r;
    }
    o->size = size;
    return 0;
}

/* Makes the file at least that long. Growing by gigabytes happens in steps, which let
 * others have a turn, and give the memory back. */
static int grow_blob(Cry *c, OpenBlob *o, uint64_t size)
{
    int r = 0;
    while (!r && o->size < size) {
        uint64_t next = MIN(size, o->size + GROW_STEP);
        r = resize_step(c, o, next);
        if (!r && next < size) {
            changed(c);
            r = prepare(c, 0);
            g_mutex_unlock(&c->lock);
            g_thread_yield();
            g_mutex_lock(&c->lock);
        }
    }
    return r;
}

static void modified(Cry *c, OpenBlob *o)
{
    changed(c);
    if (o->unlinked)
        o->orphan->mt = o->orphan->ct = now_ts();
    else
        touch_entry(c, &o->parent, &o->id);
}

/* full: why nothing can be created, or 0. */
static int open_locked(Cry *c, const char *path, int flags, mode_t mode, int full,
                       CryFile **out)
{
    Dir *d;
    Entry *e;
    const char *name;
    if (!path[1])
        return -EISDIR;
    int r = locate(c, path, &d, &e, &name);
    if (!r && e && (flags & O_CREAT) && (flags & O_EXCL))
        r = -EEXIST;
    if (!r && !e)
        r = !(flags & O_CREAT) ? -ENOENT
            : full             ? full
                               : create_item(c, path, T_FILE, mode, NULL);
    if (r)
        return r;
    if (!e)
        e = g_hash_table_lookup(d->by_name, name);
    if (e->type != T_FILE)
        return e->type == T_DIR ? -EISDIR : -ELOOP;
    OpenBlob *o = g_hash_table_lookup(c->open, &e->id);
    if (!o) {
        uint64_t size;
        if ((r = blob_info(c, &e->id, NULL, NULL, &size)))
            return r;
        o = g_new0(OpenBlob, 1);
        o->id = e->id;
        o->parent = d->id;
        o->size = size;
        g_hash_table_insert(c->open, &o->id, o);
    }
    o->refs++;
    CryFile *f = g_new0(CryFile, 1);
    f->base.v = &c->base;
    f->blob = o;
    if ((flags & O_TRUNC) && o->size) {
        r = resize_step(c, o, 0);
        modified(c, o);
        f->wrote = true;
    }
    *out = f;
    return r;
}

static void close_locked(Cry *c, CryFile *f, bool alive)
{
    OpenBlob *o = f->blob;
    if (--o->refs == 0) {
        g_hash_table_remove(c->open, &o->id);
        if (o->unlinked && alive) {
            changed(c);
            g_hash_table_remove(c->moved, &o->id);
            tree_delete(c, &o->id, -1, true);
        }
        g_free(o->orphan);
        g_free(o);
    }
    g_free(f);
}

static int cry_file_open(Vault *v, const char *path, int flags, mode_t mode,
                         VaultFile **out)
{
    Cry *c = (Cry *)v;
    CryFile *f = NULL;
    g_mutex_lock(&c->lock);
    int full = flags & O_CREAT ? prepare(c, 0) : 0;
    int r = open_locked(c, path, flags, mode, full, &f);
    if (r && f)
        close_locked(c, f, true);
    else if (!r)
        *out = &f->base;
    g_mutex_unlock(&c->lock);
    return r;
}

static ssize_t cry_file_read(VaultFile *vf, void *buf, size_t n, off_t off)
{
    Cry *c = (Cry *)vf->v;
    OpenBlob *o = ((CryFile *)vf)->blob;
    ssize_t r = 0;
    g_mutex_lock(&c->lock);
    if ((uint64_t)off < o->size) {
        n = MIN(n, o->size - (uint64_t)off);
        r = tree_read(c, &o->id, buf, n, BLOB_HEADER + (uint64_t)off);
        if (!r)
            r = (ssize_t)n;
    }
    g_mutex_unlock(&c->lock);
    return r;
}

static ssize_t cry_file_write(VaultFile *vf, const void *buf, size_t n,
                              off_t off)
{
    Cry *c = (Cry *)vf->v;
    CryFile *f = (CryFile *)vf;
    OpenBlob *o = f->blob;
    uint64_t end = (uint64_t)off + n;
    g_mutex_lock(&c->lock);
    int r = prepare(c, end > o->size ? end - o->size : 0);
    if (!r)
        r = grow_blob(c, o, end);
    if (!r)
        r = tree_write(c, &o->id, buf, n, BLOB_HEADER + (uint64_t)off);
    f->wrote = true;
    modified(c, o);
    g_mutex_unlock(&c->lock);
    return r ? r : (ssize_t)n;
}

static int cry_file_truncate(VaultFile *vf, off_t size)
{
    Cry *c = (Cry *)vf->v;
    CryFile *f = (CryFile *)vf;
    int r = 0;
    g_mutex_lock(&c->lock);
    if ((uint64_t)size != f->blob->size) {
        uint64_t old = f->blob->size, want = (uint64_t)size;
        if (want > old)
            r = prepare(c, want - old);
        if (!r)
            r = want > old ? grow_blob(c, f->blob, want) : resize_step(c, f->blob, want);
        f->wrote = true;
        modified(c, f->blob);
    }
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_file_stat(VaultFile *vf, struct stat *st)
{
    Cry *c = (Cry *)vf->v;
    OpenBlob *o = ((CryFile *)vf)->blob;
    Dir *d;
    int r = 0;
    g_mutex_lock(&c->lock);
    const Entry *e = o->orphan;
    if (!e && !(r = dir_get(c, &o->parent, &d)) && !(e = dir_find_id(d, &o->id)))
        r = -ENOENT;
    if (!r) {
        fill_stat(e, o->size, st);
        if (o->unlinked)
            st->st_nlink = 0;
    }
    g_mutex_unlock(&c->lock);
    return r;
}

/* Content goes out when a file is closed, so that a full disk is noticed by
 * whoever wrote it. Directories follow with the timer, unless space is so short
 * that it could be gone by then. */
static int flush_locked(Cry *c, CryFile *f)
{
    if (!f->wrote)
        return 0;
    int r = space_left(c) < LITTLE_SPACE || c->failed ? flush_all(c)
                                                      : blocks_write_new(c->bs);
    if (!r)
        f->wrote = false;
    return r;
}

static int cry_file_flush(VaultFile *vf)
{
    Cry *c = (Cry *)vf->v;
    g_mutex_lock(&c->lock);
    int r = flush_locked(c, (CryFile *)vf);
    g_mutex_unlock(&c->lock);
    return r;
}

static int cry_file_sync(VaultFile *vf)
{
    return cry_sync(vf->v);
}

static int cry_file_close(VaultFile *vf, bool alive)
{
    Cry *c = (Cry *)vf->v;
    g_mutex_lock(&c->lock);
    int r = alive ? flush_locked(c, (CryFile *)vf) : 0;
    close_locked(c, (CryFile *)vf, alive);
    g_mutex_unlock(&c->lock);
    return r;
}

/* ======================================================================== */
/* Life cycle                                                                */
/* ======================================================================== */

static gboolean dir_expired(gpointer key, gpointer value, gpointer now)
{
    const Dir *d = value;
    (void)key;
    return !d->dirty && (*(gint64 *)now - d->used > DIR_IDLE ||
                         *(gint64 *)now - d->loaded > DIR_AGE);
}

static gpointer timer_thread(gpointer data)
{
    Cry *c = data;
    g_mutex_lock(&c->lock);
    while (!c->stop) {
        g_cond_wait_until(&c->wake, &c->lock,
                          g_get_monotonic_time() + G_USEC_PER_SEC / 2);
        gint64 now = g_get_monotonic_time();
        if (c->stop)
            break;
        if (c->dirty_since && now - c->dirty_since >= WRITE_DELAY && now >= c->next_flush) {
            flush_all(c);
            /* A slow disk should have time for other things, too. */
            gint64 end = g_get_monotonic_time();
            c->next_flush = end + CLAMP(4 * (end - now), 0, MAX_WRITE_DELAY);
            now = end;
        }
        g_hash_table_foreach_remove(c->dirs, dir_expired, &now);
        blocks_expire(c->bs, now);
    }
    g_mutex_unlock(&c->lock);
    return NULL;
}

/* What this computer remembers about volumes, to notice when somebody swaps
 * one for another or puts old blocks back. */
static bool local_state(const char *state_dir, const char *dir,
                        const CryConfig *conf, VaultOpenFlags flags,
                        uint32_t *client, char **own_dir, GError **error)
{
    *own_dir = NULL;
    do
        random_bytes(client, sizeof *client);
    while (!*client);
    if (!state_dir)
        return true;

    g_autofree char *fs_id = hex_encode(conf->fs_id, 16, false);
    g_autofree char *base = g_build_filename(state_dir, "cryfs", NULL);
    g_autofree char *mine = g_build_filename(base, fs_id, NULL);
    g_autofree char *volumes = g_build_filename(base, "volumes.ini", NULL);
    g_autofree char *info = g_build_filename(mine, "client.ini", NULL);
    g_autofree char *real = realpath(dir, NULL);
    g_autofree char *where =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, real ? real : dir, -1);
    g_autoptr(GKeyFile) vol = g_key_file_new(), me = g_key_file_new();
    if (g_mkdir_with_parents(mine, 0700)) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "%s cannot be created: %s.", mine, g_strerror(errno));
        return false;
    }
    g_key_file_load_from_file(vol, volumes, 0, NULL);
    g_key_file_load_from_file(me, info, 0, NULL);

    /* Salted, as the hash of the key must not help anybody. */
    g_autofree char *seen = g_key_file_get_string(vol, "volumes", where, NULL);
    g_autofree char *salt = g_key_file_get_string(me, "client", "salt", NULL);
    g_autofree char *hash = g_key_file_get_string(me, "client", "key", NULL);
    g_autofree char *id = g_key_file_get_string(me, "client", "id", NULL);
    guint64 known = 0;
    bool have = salt && hash && id &&
                g_ascii_string_to_unsigned(id, 10, 1, G_MAXUINT32, &known, NULL);
    if (!salt) {
        uint8_t s[16];
        random_bytes(s, sizeof s);
        salt = hex_encode(s, sizeof s, false);
    }
    GHmac *h = g_hmac_new(G_CHECKSUM_SHA256, (guchar *)salt, strlen(salt));
    g_hmac_update(h, conf->key, conf->cipher->key_len);
    g_autofree char *now_hash = g_strdup(g_hmac_get_string(h));
    g_hmac_unref(h);

    if (!(flags & VAULT_OPEN_ACCEPT_REPLACED) &&
        ((seen && !g_str_equal(seen, fs_id)) ||
         (have && !g_str_equal(hash, now_hash)))) {
        g_set_error_literal(
            error, VAULT_ERROR, VAULT_ERROR_REPLACED,
            "This is not the CryFS volume that was in this folder last time. If "
            "you did not replace it yourself, somebody else may have.");
        return false;
    }
    if (have && !g_str_equal(hash, now_hash)) {
        have = false;           /* the old records do not apply to it */
        for (int i = 0; i < 2; i++) {
            g_autofree char *p =
                g_build_filename(mine, i ? "journal" : "versions", NULL);
            unlink(p);
        }
    }
    if (have) {
        *client = (uint32_t)known;
    } else {
        g_autofree char *text = g_strdup_printf("%u", *client);
        g_key_file_set_string(me, "client", "id", text);
        g_key_file_set_string(me, "client", "salt", salt);
        g_key_file_set_string(me, "client", "key", now_hash);
        if (!g_key_file_save_to_file(me, info, error))
            return false;
    }
    if (!seen || !g_str_equal(seen, fs_id)) {
        g_key_file_set_string(vol, "volumes", where, fs_id);
        g_key_file_save_to_file(vol, volumes, NULL);
    }
    *own_dir = g_steal_pointer(&mine);
    return true;
}

static Cry *cry_attach(const char *dir, const CryConfig *conf,
                       VaultOpenFlags flags, const char *state_dir,
                       GError **error)
{
    uint32_t client;
    g_autofree char *own_dir = NULL;
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    "The vault's folder cannot be opened: %s.",
                    g_strerror(errno));
        return NULL;
    }
    if (!local_state(state_dir, dir, conf, flags, &client, &own_dir, error)) {
        close(fd);
        return NULL;
    }
    Cry *c = g_new0(Cry, 1);
    vault_base_init(&c->base, &cryfs_backend, dir,
                    flags & VAULT_OPEN_READ_ONLY);
    c->base.cipher = g_strdup(conf->cipher->name);
    c->root_fd = fd;
    c->root = conf->root;
    c->bs = blocks_open(&c->base, fd, conf, client, own_dir, error);
    if (!c->bs) {
        close(fd);
        g_free(c->base.dir);
        g_free(c->base.cipher);
        g_free(c);
        return NULL;
    }
    c->leaf_cap = (uint32_t)(c->bs->payload - NODE_HEADER);
    c->fanout = c->leaf_cap / 16;
    g_mutex_init(&c->lock);
    g_cond_init(&c->wake);
    g_cond_init(&c->flushed);
    c->dirs = g_hash_table_new_full(id_hash, id_equal_g, NULL, dir_free);
    c->open = g_hash_table_new(id_hash, id_equal_g);
    c->moved = g_hash_table_new_full(id_hash, id_equal_g, NULL, g_free);
    c->timer = g_thread_new("cryfs", timer_thread, c);
    return c;
}

static int cry_shutdown(Vault *v)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    c->stop = true;
    g_cond_signal(&c->wake);
    g_mutex_unlock(&c->lock);
    g_thread_join(c->timer);
    g_mutex_lock(&c->lock);
    /* Deleted files that are still open somewhere will not be closed in time. */
    GHashTableIter it;
    OpenBlob *o;
    g_hash_table_iter_init(&it, c->open);
    while (!v->read_only && g_hash_table_iter_next(&it, NULL, (gpointer *)&o))
        if (o->unlinked) {
            changed(c);
            tree_delete(c, &o->id, -1, true);
        }
    int r = v->read_only ? 0 : flush_all(c);
    g_mutex_unlock(&c->lock);
    int s = blocks_close(c->bs, true);
    c->bs = NULL;
    g_hash_table_remove_all(c->dirs);
    close(c->root_fd);
    c->root_fd = -1;
    return r ? r : s;
}

static void cry_free(Vault *v)
{
    Cry *c = (Cry *)v;
    g_hash_table_unref(c->dirs);
    g_hash_table_unref(c->open);
    g_hash_table_unref(c->moved);
    g_mutex_clear(&c->lock);
    g_cond_clear(&c->wake);
    g_cond_clear(&c->flushed);
    g_free(c);
}

static void export_key(const CryConfig *conf, VaultKey *key)
{
    if (key) {
        memcpy(key->data, conf->derived, CRY_DERIVED_KEY);
        key->len = CRY_DERIVED_KEY;
    }
}

static Vault *cry_open(const char *dir, const VaultSecret *secret,
                       VaultOpenFlags flags, const char *state_dir,
                       VaultKey *key, GError **error)
{
    g_autoptr(CryConfig) conf = cry_config_load(dir, secret, error);
    Dir *d;
    if (!conf)
        return NULL;
    if (conf->exclusive && !(flags & VAULT_OPEN_READ_ONLY)) {
        if (!(flags & VAULT_OPEN_UNBIND_CLIENT)) {
            g_set_error_literal(
                error, VAULT_ERROR, VAULT_ERROR_SINGLE_CLIENT,
                "This volume was created for use on one computer only, so that "
                "CryFS can tell when a block goes missing. Using it here means "
                "giving up that check.");
            return NULL;
        }
        conf->exclusive = false;
        if (!cry_config_save(conf, dir, error))
            return NULL;
    }
    Cry *c = cry_attach(dir, conf, flags, state_dir, error);
    if (!c)
        return NULL;
    g_mutex_lock(&c->lock);
    if (flags & VAULT_OPEN_ACCEPT_OLDER)
        blocks_forget_versions(c->bs);
    int r = dir_get(c, &c->root, &d);
    g_mutex_unlock(&c->lock);
    if (r && c->base.rolled_back) {
        g_set_error_literal(
            error, VAULT_ERROR, VAULT_ERROR_ROLLED_BACK,
            "The volume is in an older state than when it was last open here. "
            "That is normal after restoring a backup. Otherwise somebody may "
            "have put old files back.");
        vault_unref(&c->base);
        return NULL;
    }
    if (r) {
        g_autofree char *why = vault_last_damage(&c->base);
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_FAILED,
                    "The volume's root folder cannot be read. %s.",
                    why ? why : g_strerror(-r));
        vault_unref(&c->base);
        return NULL;
    }
    export_key(conf, key);
    return &c->base;
}

static bool cry_create(const char *dir, const VaultCreateOptions *o,
                       const char *password, VaultKey *key, GError **error)
{
    static const BlockId none;
    g_autoptr(CryConfig) conf = cry_config_new(o->cipher, o->fast_kdf);
    if (o->block_size)
        conf->block_size = (uint64_t)o->block_size;
    if (!cry_config_set_password(conf, password, error))
        return false;
    /* No state: this computer gets to know the volume when it is opened. */
    Cry *c = cry_attach(dir, conf, 0, NULL, error);
    if (!c)
        return false;
    g_mutex_lock(&c->lock);
    conf->root = c->root = blob_new(c, T_DIR, &none);
    changed(c);
    g_mutex_unlock(&c->lock);
    int r = vault_lock(&c->base);
    vault_unref(&c->base);
    if (r) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(-r),
                    "The volume could not be written: %s.", g_strerror(-r));
        return false;
    }
    if (!cry_config_save(conf, dir, error))
        return false;
    export_key(conf, key);
    return true;
}

static bool cry_derive(const char *dir, const VaultSecret *secret, VaultKey *key,
                       GError **error)
{
    g_autoptr(CryConfig) conf = cry_config_load(dir, secret, error);
    if (conf)
        export_key(conf, key);
    return conf != NULL;
}

static bool cry_change_password(const char *dir, const VaultSecret *old,
                                const char *new_password, VaultKey *key,
                                GError **error)
{
    g_autoptr(CryConfig) conf = cry_config_load(dir, old, error);
    if (!conf || !cry_config_set_password(conf, new_password, error) ||
        !cry_config_save(conf, dir, error))
        return false;
    export_key(conf, key);
    return true;
}

static void cry_accept_state(Vault *v)
{
    Cry *c = (Cry *)v;
    g_mutex_lock(&c->lock);
    blocks_forget_versions(c->bs);
    g_mutex_unlock(&c->lock);
}

const Backend cryfs_backend = {
    .type = VAULT_CRYFS,
    .config_name = CRY_CONF_NAME,
    .ciphers = cry_cipher_names,
    .create = cry_create,
    .open = cry_open,
    .derive = cry_derive,
    .change_password = cry_change_password,
    .shutdown = cry_shutdown,
    .free = cry_free,
    .stat = cry_stat,
    .list = cry_list,
    .mkdir = cry_mkdir,
    .rmdir = cry_rmdir,
    .unlink = cry_unlink,
    .rename = cry_rename,
    .symlink = cry_symlink,
    .readlink = cry_readlink,
    .chmod = cry_chmod,
    .chown = cry_chown,
    .utimens = cry_utimens,
    .statvfs = cry_statvfs,
    .sync = cry_sync,
    .accept_state = cry_accept_state,
    .file_open = cry_file_open,
    .file_read = cry_file_read,
    .file_write = cry_file_write,
    .file_truncate = cry_file_truncate,
    .file_stat = cry_file_stat,
    .file_flush = cry_file_flush,
    .file_sync = cry_file_sync,
    .file_close = cry_file_close,
};
