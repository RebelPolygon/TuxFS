/* TuxFS - repair data: brings back damaged parts of a vault.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The files are divided into volumes of up to 256 MiB, each protected by itself:
 * a change only makes it necessary to redo the volumes it touches. A volume is
 * seen as a row of 4 KiB blocks. Block b belongs to group b % groups, and each
 * group of up to 231 blocks gets some more by Reed-Solomon, stored in the same
 * order. As neighbours are in different groups, a large damaged stretch is no
 * worse than many small ones.
 *
 * Layout of a volume, little endian, all of it in pages of 4 KiB:
 *   head, index, repair blocks, index again, head again
 * Every page ends with its checksum, so of the two copies each page can be taken
 * from the one that is still good.
 *
 * What counts as damage? Content that differs although nobody wrote to the file.
 * Many programs can set the time of a file back after changing it, but not the time of
 * the last change that the system itself keeps (ctime). If that is newer, a file that
 * differs is only called doubtful, and left alone unless the user knows better. */
#define _GNU_SOURCE
#include "repair.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include "rs.h"

#define PAGE            4096
#define TARGET          (G_GUINT64_CONSTANT(256) << 20)
#define CHUNK           (16u << 20)
#define HEAD_MAGIC      "TuxFSrep"
#define FOOT_MAGIC      "TuxFSend"
#define LISTED          200         /* names in a report */
/* More than any volume has: these are used for allocations. */
#define MOST_BLOCKS     (1u << 24)
#define MOST_REPAIR     (1u << 24)
#define MOST_INDEX      (1u << 17)

/* ======================================================================== */
/* Helpers                                                                   */
/* ======================================================================== */

static bool fail(GError **error, int e, const char *what)
{
    g_set_error(error, G_IO_ERROR, g_io_error_from_errno(e), "%s: %s.", what,
                g_strerror(e));
    return false;
}

static bool stopped(GError **error)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CANCELLED, "Stopped.");
    return false;
}

static void total(const Progress *p, guint64 bytes)
{
    if (p)
        p->total(p->data, bytes);
}

static bool advance(const Progress *p, guint64 bytes)
{
    return !p || p->advance(p->data, bytes);
}

/* Bytes read; less than n only at the end of the file. */
static ssize_t read_at(int fd, void *buf, size_t n, guint64 at)
{
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, (char *)buf + done, n - done, (off_t)(at + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return -errno;
        if (!r)
            break;
        done += (size_t)r;
    }
    return (ssize_t)done;
}

static int write_at(int fd, const void *buf, size_t n, guint64 at)
{
    for (size_t done = 0; done < n;) {
        ssize_t r = pwrite(fd, (const char *)buf + done, n - done,
                           (off_t)(at + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return r ? -errno : -EIO;
        done += (size_t)r;
    }
    return 0;
}

/* ---- several threads ------------------------------------------------------ */

typedef struct {
    void   (*func)(int i, int n, gpointer data);
    gpointer data;
    int      n, next, left;
    GMutex   lock;
    GCond    done;
} Parallel;

static void parallel_work(gpointer data, gpointer unused)
{
    Parallel *p = data;
    int i = g_atomic_int_add(&p->next, 1);
    p->func(i, p->n, p->data);
    g_mutex_lock(&p->lock);
    if (!--p->left)
        g_cond_signal(&p->done);
    g_mutex_unlock(&p->lock);
}

/* Calls func(0..n-1, n) at the same time and waits for all of them. */
static void parallel(void (*func)(int i, int n, gpointer data), gpointer data)
{
    static GThreadPool *pool;
    static gsize ready;
    int n = CLAMP((int)g_get_num_processors(), 1, 16);
    if (g_once_init_enter(&ready)) {
        pool = g_thread_pool_new(parallel_work, NULL, 16, FALSE, NULL);
        g_once_init_leave(&ready, 1);
    }
    Parallel p = {func, data, n, 0, n, {0}, {0}};
    g_mutex_init(&p.lock);
    g_cond_init(&p.done);
    for (int i = 0; i < n; i++)
        g_thread_pool_push(pool, &p, NULL);
    g_mutex_lock(&p.lock);
    while (p.left)
        g_cond_wait(&p.done, &p.lock);
    g_mutex_unlock(&p.lock);
    g_mutex_clear(&p.lock);
    g_cond_clear(&p.done);
}

/* ---- numbers in the files --------------------------------------------------- */

static void put(GByteArray *a, guint64 v, guint bytes)
{
    guint64 le = GUINT64_TO_LE(v);
    g_byte_array_append(a, (const guint8 *)&le, bytes);
}

typedef struct {
    const guint8 *p, *end;
    bool          bad;
} In;

static guint64 get(In *in, guint bytes)
{
    guint64 v = 0;
    if ((gsize)(in->end - in->p) < bytes) {
        in->bad = true;
        return 0;
    }
    memcpy(&v, in->p, bytes);
    in->p += bytes;
    return GUINT64_FROM_LE(v);
}

/* ======================================================================== */
/* Volumes                                                                   */
/* ======================================================================== */

/* A file, or a stretch of a large one. */
typedef struct {
    char   *path;                   /* below the vault's folder */
    guint64 size;                   /* of the whole file */
    gint64  mtime;                  /* nanoseconds; -1: changed while being read */
    gint64  ctime;                  /* the same for the system's own; 0: not known */
    guint32 mode;
    guint64 from, len;              /* which part of it */
    guint64 first;                  /* block of the volume where it begins */
} Part;

typedef struct {
    char      *file;                /* its path, or NULL inside another file */
    int        fd;
    guint64    base;                /* where it starts there */
    guint32    percent, groups, rows;
    guint64    blocks;
    gint64     made;
    GPtrArray *parts;
    guint64   *sums;                /* of the blocks, then of the repair blocks */
    guint32    index_pages;
    guint      bad_pages;           /* in either copy of head and index */
    bool       hurt;                /* anything else damaged in here */
} Volume;

/* Where the protected data is: a folder, or one open file. */
typedef struct {
    int     dir;
    int     fd;                     /* -1: a folder */
    guint64 len;
    /* The folder used last, see parent_of() */
    int     parent;
    char   *parent_path;
    /* The file read last */
    int     open;
    const Part *open_part;
} Source;

static guint64 blocks_of(guint64 len)
{
    return (len + PAGE - 1) / PAGE;
}

static void part_free(gpointer data)
{
    g_free(((Part *)data)->path);
    g_free(data);
}

static void volume_free(gpointer data)
{
    Volume *v = data;
    if (v->file && v->fd >= 0)
        close(v->fd);
    g_free(v->file);
    g_ptr_array_unref(v->parts);
    g_free(v->sums);
    g_free(v);
}

static Volume *volume_new(void)
{
    Volume *v = g_new0(Volume, 1);
    v->fd = -1;
    v->parts = g_ptr_array_new_with_free_func(part_free);
    return v;
}

static guint64 volume_size(const Volume *v)
{
    return (2 + 2 * (guint64)v->index_pages + (guint64)v->groups * v->rows) * PAGE;
}

static guint32 group_size(const Volume *v, guint32 g)
{
    return (guint32)(v->blocks / v->groups + (g < v->blocks % v->groups));
}

/* Decides on groups and repair blocks for the parts at hand. */
static void volume_plan(Volume *v, int percent)
{
    guint32 widest = 25500 / (100 + (guint32)percent);
    v->percent = (guint32)percent;
    v->blocks = 0;
    for (guint i = 0; i < v->parts->len; i++) {
        Part *p = v->parts->pdata[i];
        p->first = v->blocks;
        v->blocks += blocks_of(p->len);
    }
    v->groups = MAX(1, (guint32)((v->blocks + widest - 1) / widest));
    guint32 k = (guint32)((v->blocks + v->groups - 1) / v->groups);
    v->rows = CLAMP((k * (guint32)percent + 99) / 100, 2, 255 - k);
}

/* ---- reading what is protected ---------------------------------------------- */

/* Opens the folder that a path is in, one step after the other: repair data from
 * somebody else could have paths that lead out of the vault by way of a link. It is
 * kept for the next time, so it must not be closed. *name is the rest of the path. */
static int parent_of(Source *s, const char *path, bool make, const char **name)
{
    const char *slash = strrchr(path, '/');
    *name = slash ? slash + 1 : path;
    if (!slash)
        return s->dir;
    g_autofree char *folder = g_strndup(path, (gsize)(slash - path));
    if (s->parent >= 0 && !g_strcmp0(s->parent_path, folder))
        return s->parent;
    if (s->parent >= 0)
        close(s->parent);
    s->parent = -1;
    g_clear_pointer(&s->parent_path, g_free);
    g_auto(GStrv) steps = g_strsplit(folder, "/", -1);
    int fd = dup(s->dir);
    for (int i = 0; steps[i] && fd >= 0; i++) {
        const int how = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
        int next = openat(fd, steps[i], how);
        if (next < 0 && errno == ENOENT && make && !mkdirat(fd, steps[i], 0755))
            next = openat(fd, steps[i], how);
        int e = errno;
        close(fd);
        errno = e;
        fd = next;
    }
    s->parent = fd;
    if (fd >= 0)
        s->parent_path = g_steal_pointer(&folder);
    return fd;
}

static int part_open(Source *s, const Part *p)
{
    const char *name;
    if (s->fd >= 0)
        return s->fd;
    if (s->open_part == p)
        return s->open;
    if (s->open >= 0)
        close(s->open);
    s->open = -1;
    s->open_part = p;
    int dir = S_ISLNK(p->mode) ? -1 : parent_of(s, p->path, false, &name);
    if (dir >= 0)
        s->open = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    return s->open;
}

static void source_close(Source *s)
{
    if (s->open >= 0)
        close(s->open);
    if (s->parent >= 0)
        close(s->parent);
    s->open = s->parent = -1;
    s->open_part = NULL;
    g_clear_pointer(&s->parent_path, g_free);
}

/* The part that has block b: the last one that does not start after it, as empty
 * files have no blocks. */
static Part *part_at(const Volume *v, guint64 b)
{
    guint lo = 0, hi = v->parts->len - 1;
    while (lo < hi) {
        guint mid = lo + (hi - lo + 1) / 2;
        if (((Part *)v->parts->pdata[mid])->first <= b)
            lo = mid;
        else
            hi = mid - 1;
    }
    return v->parts->pdata[lo];
}

/* Fills buf with n blocks from b on. What cannot be read is zero, and marked in
 * unread if that is given. Returns whether everything was there. */
static bool read_blocks(Source *s, const Volume *v, guint64 b, guint64 n,
                        guint8 *buf, guint8 *unread)
{
    bool all = true;
    memset(buf, 0, n * PAGE);
    for (guint64 i = 0; i < n;) {
        const Part *p = part_at(v, b + i);
        guint64 inside = b + i - p->first;
        guint64 here = MIN(n - i, blocks_of(p->len) - inside);
        guint64 at = inside * PAGE, len = MIN(here * PAGE, p->len - at);
        guint8 *to = buf + i * PAGE;
        ssize_t r = -EIO;
        if (S_ISLNK(p->mode) && s->fd < 0) {
            char target[PAGE];
            const char *name;
            int dir = parent_of(s, p->path, false, &name);
            ssize_t t = dir < 0 ? -1 : readlinkat(dir, name, target, sizeof target);
            if (t == (ssize_t)p->len && !at) {
                memcpy(to, target, (size_t)t);
                r = t;
            }
        } else {
            int fd = part_open(s, p);
            r = fd < 0 ? -errno : read_at(fd, to, len, p->from + at);
            /* A bad place on the disk: get what is around it. */
            for (guint64 k = 0; fd >= 0 && r == -EIO && k < here; k++) {
                size_t want = (size_t)MIN(PAGE, len - k * PAGE);
                if (read_at(fd, to + k * PAGE, want, p->from + at + k * PAGE) !=
                    (ssize_t)want) {
                    memset(to + k * PAGE, 0, PAGE);
                    all = false;
                    if (unread)
                        unread[i + k] = 1;
                }
                if (k + 1 == here)
                    r = (ssize_t)len;
            }
        }
        if (r != (ssize_t)len) {
            all = false;
            for (guint64 k = r > 0 ? (guint64)r / PAGE : 0; unread && k < here; k++)
                unread[i + k] = 1;
        }
        i += here;
    }
    return all;
}

/* ---- making them ---------------------------------------------------------------- */

typedef struct {
    Volume       *v;
    const guint8 *data;
    guint8       *parity;
    guint64       first, n;
} Encode;

static void encode_work(int i, int n, gpointer data)
{
    Encode *e = data;
    Volume *v = e->v;
    for (guint64 k = 0; k < e->n; k++) {
        guint64 b = e->first + k;
        guint32 g = (guint32)(b % v->groups);
        if (g % (guint32)n != (guint32)i)
            continue;
        const guint8 *in = e->data + k * PAGE;
        v->sums[b] = block_sum(in, PAGE);
        for (guint32 r = 0; r < v->rows; r++)
            rs_add(e->parity + ((guint64)r * v->groups + g) * PAGE, in,
                   rs_coef((int)r, (int)(b / v->groups)), PAGE);
    }
}

static void parity_sums_work(int i, int n, gpointer data)
{
    Encode *e = data;
    guint64 all = (guint64)e->v->groups * e->v->rows;
    for (guint64 k = (guint64)i; k < all; k += (guint64)n)
        e->v->sums[e->v->blocks + k] = block_sum(e->parity + k * PAGE, PAGE);
}

static guint64 page_sum(const guint8 *page, guint64 number)
{
    return block_sum(page, PAGE - 8) + number * G_GUINT64_CONSTANT(0x9E3779B97F4A7C15);
}

static void page_seal(guint8 *page, guint64 number)
{
    guint64 sum = GUINT64_TO_LE(page_sum(page, number));
    memcpy(page + PAGE - 8, &sum, 8);
}

static bool page_good(const guint8 *page, guint64 number)
{
    guint64 sum;
    memcpy(&sum, page + PAGE - 8, 8);
    return GUINT64_FROM_LE(sum) == page_sum(page, number);
}

/* Version 2 has the ctimes, which a single file does not need. */
static guint32 volume_version(const Volume *v)
{
    for (guint i = 0; i < v->parts->len; i++)
        if (((Part *)v->parts->pdata[i])->ctime)
            return 2;
    return 1;
}

static void volume_head(const Volume *v, guint64 index_len, guint8 page[PAGE])
{
    g_autoptr(GByteArray) a = g_byte_array_new();
    memset(page, 0, PAGE);
    g_byte_array_append(a, (const guint8 *)HEAD_MAGIC, 8);
    put(a, volume_version(v), 4);
    put(a, v->percent, 4);
    put(a, v->blocks, 8);
    put(a, v->groups, 4);
    put(a, v->rows, 4);
    put(a, v->parts->len, 4);
    put(a, v->index_pages, 4);
    put(a, index_len, 8);
    put(a, (guint64)v->made, 8);
    memcpy(page, a->data, a->len);
    page_seal(page, 0);
}

static GByteArray *volume_index(const Volume *v)
{
    GByteArray *a = g_byte_array_new();
    const bool ctimes = volume_version(v) > 1;
    for (guint i = 0; i < v->parts->len; i++) {
        const Part *p = v->parts->pdata[i];
        size_t n = strlen(p->path);
        put(a, n, 2);
        g_byte_array_append(a, (const guint8 *)p->path, (guint)n);
        put(a, p->size, 8);
        put(a, (guint64)p->mtime, 8);
        if (ctimes)
            put(a, (guint64)p->ctime, 8);
        put(a, p->mode, 4);
        put(a, p->from, 8);
        put(a, p->len, 8);
    }
    for (guint64 i = 0; i < v->blocks + (guint64)v->groups * v->rows; i++)
        put(a, v->sums[i], 8);
    return a;
}

/* Reads the parts of v from the source and writes the volume to fd at base. */
static bool volume_write(Volume *v, Source *s, int fd, guint64 base,
                         const Progress *progress, GError **error)
{
    guint64 repair = (guint64)v->groups * v->rows;
    g_autofree guint8 *data = g_malloc(MIN(CHUNK, MAX(v->blocks, 1) * PAGE));
    guint8 *parity = g_try_malloc0(repair * PAGE);
    bool ok = parity != NULL;
    if (!ok)
        return fail(error, ENOMEM, "Repair data could not be made");
    v->sums = g_new0(guint64, v->blocks + repair);
    v->made = g_get_real_time() / G_USEC_PER_SEC;
    for (guint64 b = 0; ok && b < v->blocks;) {
        guint64 n = MIN(CHUNK / PAGE, v->blocks - b);
        g_autofree guint8 *unread = g_malloc0(n);
        if (!read_blocks(s, v, b, n, data, unread))
            /* Protect it nevertheless, but never call it damaged later. */
            for (guint64 k = 0; k < n; k++)
                if (unread[k])
                    part_at(v, b + k)->mtime = -1;
        Encode e = {v, data, parity, b, n};
        parallel(encode_work, &e);
        b += n;
        if (!advance(progress, n * PAGE))
            ok = stopped(error);
    }
    source_close(s);
    if (ok) {
        Encode e = {v, NULL, parity, 0, 0};
        guint8 head[PAGE], page[PAGE];
        int r = 0;
        parallel(parity_sums_work, &e);
        g_autoptr(GByteArray) index = volume_index(v);
        v->index_pages = (index->len + PAGE - 9) / (PAGE - 8);
        volume_head(v, index->len, head);
        guint64 at = base;
        for (int copy = 0; copy < 2 && !r; copy++) {
            if (!copy) {
                r = write_at(fd, head, PAGE, at);
                at += PAGE;
            }
            for (guint32 i = 0; i < v->index_pages && !r; i++, at += PAGE) {
                gsize off = (gsize)i * (PAGE - 8);
                gsize n = MIN(PAGE - 8, index->len - off);
                memset(page, 0, PAGE);
                memcpy(page, index->data + off, n);
                page_seal(page, i + 1);
                r = write_at(fd, page, PAGE, at);
            }
            if (!copy && !r) {
                r = write_at(fd, parity, repair * PAGE, at);
                at += repair * PAGE;
            } else if (!r) {
                r = write_at(fd, head, PAGE, at);
            }
        }
        if (r)
            ok = fail(error, -r, "Repair data could not be written");
    }
    g_free(parity);
    return ok;
}

/* ---- opening them --------------------------------------------------------------------- */

static bool path_fine(const char *p, bool single)
{
    if (single)
        return !*p;
    if (!*p || *p == '/')
        return false;
    g_auto(GStrv) names = g_strsplit(p, "/", -1);
    for (int i = 0; names[i]; i++)
        if (!*names[i] || g_str_equal(names[i], ".") || g_str_equal(names[i], ".."))
            return false;
    return true;
}

typedef struct {
    guint64 index_len;
    guint32 version, parts;
} Head;

/* The numbers in a head are used for allocations, so they have to make sense. */
static bool head_parse(Volume *v, const guint8 *page, Head *h)
{
    In in = {page + 8, page + PAGE - 8, false};
    if (memcmp(page, HEAD_MAGIC, 8) || !page_good(page, 0))
        return false;
    h->version = (guint32)get(&in, 4);
    v->percent = (guint32)get(&in, 4);
    v->blocks = get(&in, 8);
    v->groups = (guint32)get(&in, 4);
    v->rows = (guint32)get(&in, 4);
    h->parts = (guint32)get(&in, 4);
    v->index_pages = (guint32)get(&in, 4);
    h->index_len = get(&in, 8);
    v->made = (gint64)get(&in, 8);
    return (h->version == 1 || h->version == 2) && v->percent <= 200 &&
           v->blocks <= MOST_BLOCKS && v->groups && v->rows && v->rows < 255 &&
           v->groups <= MAX(v->blocks, 1) && group_size(v, 0) + v->rows <= 255 &&
           (guint64)v->groups * v->rows <= MOST_REPAIR &&
           h->index_len <= (guint64)v->index_pages * (PAGE - 8) &&
           v->index_pages <= MOST_INDEX;
}

/* end is where the volume ends if that is known, else 0. NULL: not one. */
static Volume *volume_open(int fd, guint64 base, guint64 end, bool single)
{
    Volume *v = volume_new();
    guint8 page[PAGE];
    Head h;
    v->fd = fd;
    v->base = base;
    bool first = read_at(fd, page, PAGE, base) == PAGE && head_parse(v, page, &h);
    if (!first) {
        v->bad_pages++;
        if (end < base + 2 * PAGE || read_at(fd, page, PAGE, end - PAGE) != PAGE ||
            !head_parse(v, page, &h) || volume_size(v) != end - base) {
            volume_free(v);
            return NULL;
        }
    } else if (read_at(fd, page, PAGE, base + volume_size(v) - PAGE) != PAGE ||
               !page_good(page, 0)) {
        v->bad_pages++;
    }
    g_autofree guint8 *index = g_try_malloc0((gsize)v->index_pages * (PAGE - 8) + 1);
    guint64 second = base + (1 + (guint64)v->index_pages +
                             (guint64)v->groups * v->rows) * PAGE;
    bool ok = index != NULL;
    for (guint32 i = 0; ok && i < v->index_pages; i++) {
        bool good = false;
        for (int copy = 0; copy < 2; copy++) {
            guint64 at = (copy ? second : base + PAGE) + (guint64)i * PAGE;
            guint8 p[PAGE];
            if (read_at(fd, p, PAGE, at) == PAGE && page_good(p, i + 1)) {
                memcpy(index + (gsize)i * (PAGE - 8), p, PAGE - 8);
                good = true;
            } else {
                v->bad_pages++;
            }
        }
        ok = good;
    }
    In in = {index, index + (ok ? h.index_len : 0), !ok};
    guint64 blocks = 0;
    for (guint32 i = 0; i < h.parts && !in.bad; i++) {
        Part *p = g_new0(Part, 1);
        guint n = (guint)get(&in, 2);
        if ((gsize)(in.end - in.p) < n)
            in.bad = true;
        else
            p->path = g_strndup((const char *)in.p, n), in.p += n;
        p->size = get(&in, 8);
        p->mtime = (gint64)get(&in, 8);
        p->ctime = h.version > 1 ? (gint64)get(&in, 8) : 0;
        p->mode = (guint32)get(&in, 4);
        p->from = get(&in, 8);
        p->len = get(&in, 8);
        p->first = blocks;
        blocks += blocks_of(p->len);
        in.bad |= !p->path || !path_fine(p->path, single) || p->from > p->size ||
                  p->len > p->size - p->from || blocks > v->blocks ||
                  p->from % PAGE;
        g_ptr_array_add(v->parts, p);
    }
    guint64 all = v->blocks + (guint64)v->groups * v->rows;
    if (in.bad || blocks != v->blocks || (guint64)(in.end - in.p) != all * 8) {
        volume_free(v);
        return NULL;
    }
    v->sums = g_new(guint64, all);
    for (guint64 i = 0; i < all; i++)
        v->sums[i] = get(&in, 8);
    return v;
}

/* ======================================================================== */
/* Finding and repairing damage                                              */
/* ======================================================================== */

typedef enum { FILE_FINE, FILE_CHANGED, FILE_DAMAGED, FILE_DOUBTFUL, FILE_MISSING } State;

/* What is known about one file while looking for damage. */
typedef struct {
    State   state;
    bool    here;                   /* there is one */
    guint64 size;                   /* and what it is like */
    gint64  mtime, ctime;           /* ctime: 0 if it means nothing here */
    guint32 mode;
    bool    touched;                /* by us */
    const Part *best;               /* the version to go by */
    int     match;                  /* how well that fits what is there */
    guint64 lost;                   /* blocks nobody can bring back */
    guint64 wanted, done;           /* blocks to be written, and written */
    char   *temp;                   /* a missing file being put together */
    bool    failed, fixed;
} File;

static void file_free(gpointer data)
{
    g_free(((File *)data)->temp);
    g_free(data);
}

static gint64 time_of(const struct timespec *t)
{
    return t->tv_sec * G_GINT64_CONSTANT(1000000000) + t->tv_nsec;
}

/* Whether a file system keeps the time of the last change for good. FAT does not, and
 * others make one up. */
static bool keeps_ctime(int fd)
{
    struct statfs s;
    if (fstatfs(fd, &s))
        return false;
    switch ((guint32)s.f_type) {
    case 0xef53:                    /* ext2 to ext4 */
    case 0x9123683e:                /* btrfs */
    case 0x58465342:                /* XFS */
    case 0xf2f52010:                /* F2FS */
    case 0x2fc12fc1:                /* ZFS */
    case 0xca451a4e:                /* bcachefs */
    case 0x01021994:                /* tmpfs */
    case 0x794c7630:                /* overlayfs, in containers */
        return true;
    default:
        return false;
    }
}

/* Whether somebody wrote to the file, or changed something about it, since then. */
static bool ctime_newer(const File *f, const Part *p)
{
    return f->ctime && p->ctime && f->ctime != p->ctime;
}

typedef struct {
    Source      s;
    RepairMode  mode;
    GHashTable *files;              /* path -> File; for a single file just "" */
    const Progress *progress;
    RepairReport *report;
} Run;

static bool same_version(const Part *a, const Part *b)
{
    return a->size == b->size && a->mtime == b->mtime && a->ctime == b->ctime;
}

/* What it means that this file is not as it was. */
static State not_the_same(const File *f)
{
    bool unknown = !f->ctime || !f->best->ctime;
    return ctime_newer(f, f->best) || (unknown && f->size != f->best->size)
               ? FILE_DOUBTFUL : FILE_DAMAGED;
}

static bool to_be_written(const Run *run, const File *f)
{
    return run->mode & (f->state == FILE_MISSING    ? REPAIR_BRING_BACK
                        : f->state == FILE_DOUBTFUL ? REPAIR_DOUBTFUL
                        : f->state == FILE_DAMAGED  ? REPAIR_FIX : 0);
}

/* Whether damage in this part matters; if not, something newer covers it. */
static File *part_file(Run *run, const Part *p)
{
    File *f = g_hash_table_lookup(run->files, p->path);
    return f && f->state != FILE_CHANGED && same_version(p, f->best) ? f : NULL;
}

typedef struct {
    Volume       *v;
    const guint8 *data, *unread;
    guint8       *bad;              /* per block */
    guint64       first, n;
} Verify;

static void verify_work(int i, int n, gpointer data)
{
    Verify *c = data;
    for (guint64 k = (guint64)i; k < c->n; k += (guint64)n)
        c->bad[c->first + k] =
            c->unread[k] ||
            block_sum(c->data + k * PAGE, PAGE) != c->v->sums[c->first + k];
}

/* Undamaged blocks are taken out of the sums, which leaves the damaged ones. */
typedef struct {
    Volume       *v;
    const guint8 *data;
    const guint8 *bad;
    guint64       first, n;
    int          *slot;             /* per group: index into the next, or -1 */
    guint8      **sums;             /* per slot: as many blocks as are lost */
    int         (*rows)[255];
    int          *lost;
} Reduce;

static void reduce_work(int i, int n, gpointer data)
{
    Reduce *e = data;
    for (guint64 k = 0; k < e->n; k++) {
        guint64 b = e->first + k;
        guint32 g = (guint32)(b % e->v->groups);
        int s = e->slot[g];
        if (g % (guint32)n != (guint32)i || s < 0 || e->bad[b])
            continue;
        for (int r = 0; r < e->lost[s]; r++)
            rs_add(e->sums[s] + (gsize)r * PAGE, e->data + k * PAGE,
                   rs_coef(e->rows[s][r], (int)(b / e->v->groups)), PAGE);
    }
}

/* Opens a file that is there but damaged, unless somebody else has written to it since
 * it was looked at. gocryptfs makes some of its files read-only, which only root could
 * ignore. */
static int damaged_open(Run *run, const char *path, File *f)
{
    const char *name;
    struct stat st;
    int dir = parent_of(&run->s, path, false, &name);
    if (dir < 0 || fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
        return -1;
    if (!f->touched && ((guint64)st.st_size != f->size || time_of(&st.st_mtim) != f->mtime ||
                        (f->ctime && time_of(&st.st_ctim) != f->ctime)))
        return -1;
    f->touched = true;
    if (!(st.st_mode & 0200) && fchmodat(dir, name, (st.st_mode & 07777) | 0200, 0))
        return -1;
    return openat(dir, name, O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
}

/* As it was when it was protected. Always at once, so that being stopped halfway does
 * not leave a file that looks changed. */
static bool as_before(int fd, const Part *p)
{
    struct timespec ts[2] = {{0, UTIME_OMIT},
                             {p->mtime / 1000000000, p->mtime % 1000000000}};
    return !fchmod(fd, p->mode & 07777) && !futimens(fd, ts);
}

/* Opens what a repaired block goes to. */
static int target_open(Run *run, const Part *p, File *f)
{
    const char *name;
    if (run->s.fd >= 0)
        return run->s.fd;
    if (f->state != FILE_MISSING)
        return damaged_open(run, p->path, f);
    bool begin = !f->temp;
    if (begin)
        f->temp = g_strdup_printf("%s.tuxfs-repair", p->path);
    int dir = parent_of(&run->s, f->temp, true, &name);
    if (dir < 0)
        return -1;
    if (begin)
        unlinkat(dir, name, 0);
    return openat(dir, name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
}

/* Writes one block that was brought back. */
static void put_block(Run *run, const Part *p, File *f, guint64 b, const guint8 *data)
{
    guint64 at = (b - p->first) * PAGE;
    size_t n = (size_t)MIN(PAGE, p->len - at);
    if (S_ISLNK(p->mode) && run->s.fd < 0) {
        g_autofree char *to = g_strndup((const char *)data, n);
        const char *name;
        int dir = parent_of(&run->s, p->path, true, &name);
        struct stat st;
        if (dir >= 0 && !fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISLNK(st.st_mode))
            unlinkat(dir, name, 0);
        if (dir < 0 || symlinkat(to, dir, name))
            f->failed = true;
        else
            f->done++;
        return;
    }
    int fd = target_open(run, p, f);
    if (fd < 0 || write_at(fd, data, n, p->from + at) ||
        (f->state != FILE_MISSING && run->s.fd < 0 && !as_before(fd, p)))
        f->failed = true;
    else
        f->done++;
    if (fd >= 0 && run->s.fd < 0)
        close(fd);
}

/* Looks at one volume, and repairs what the mode asks for. */
static bool volume_run(Run *run, Volume *v, GError **error)
{
    g_autofree guint8 *data = g_malloc(MIN(CHUNK, MAX(v->blocks, 1) * PAGE));
    g_autofree guint8 *bad = g_malloc0(v->blocks + 1);
    g_autofree guint8 *unread = g_malloc(CHUNK / PAGE);
    guint64 repair = (guint64)v->groups * v->rows, n_bad = 0;
    for (guint64 b = 0; b < v->blocks;) {
        guint64 n = MIN(CHUNK / PAGE, v->blocks - b);
        memset(unread, 0, n);
        read_blocks(&run->s, v, b, n, data, unread);
        Verify c = {v, data, unread, bad, b, n};
        parallel(verify_work, &c);
        b += n;
        if (!advance(run->progress, n * PAGE)) {
            source_close(&run->s);
            return stopped(error);
        }
    }
    source_close(&run->s);

    /* Is the repair data itself in order? */
    guint64 parity_at = v->base + (1 + (guint64)v->index_pages) * PAGE;
    g_autofree guint8 *bad_repair = g_malloc0(repair);
    guint8 page[PAGE];
    v->hurt = v->bad_pages > 0;
    for (guint64 i = 0; i < repair; i++) {
        bad_repair[i] = read_at(v->fd, page, PAGE, parity_at + i * PAGE) != PAGE ||
                        block_sum(page, PAGE) != v->sums[v->blocks + i];
        v->hurt |= bad_repair[i];
    }
    run->report->bad_volumes += v->hurt;

    /* Sort out whose blocks these are, and which groups can be solved. */
    g_autofree int *lost = g_new0(int, v->groups), *good = g_new0(int, v->groups);
    g_autofree guint8 *wanted = g_malloc0(v->groups);
    for (guint64 b = 0; b < v->blocks; b++)
        lost[b % v->groups] += bad[b];
    for (guint64 i = 0; i < repair; i++)
        good[i % v->groups] += !bad_repair[i];
    for (guint64 b = 0; b < v->blocks; b++) {
        if (!bad[b])
            continue;
        const Part *p = part_at(v, b);
        File *f = part_file(run, p);
        guint32 g = (guint32)(b % v->groups);
        if (!f)
            continue;
        if (f->state == FILE_FINE)
            f->state = not_the_same(f);
        if (lost[g] > good[g]) {
            f->lost++;
        } else if (to_be_written(run, f)) {
            f->wanted++;
            wanted[g] = 1;
            n_bad++;
        }
    }
    if (!n_bad)
        return true;

    /* Second pass over the data for the groups concerned. */
    g_autofree int *slot = g_new(int, v->groups);
    int slots = 0;
    for (guint32 g = 0; g < v->groups; g++)
        slot[g] = wanted[g] ? slots++ : -1;
    g_autofree int *slot_lost = g_new(int, slots);
    int (*rows)[255] = g_malloc((gsize)slots * sizeof *rows);
    g_autofree guint8 **sums = g_new0(guint8 *, slots);
    bool ok = true;
    for (guint32 g = 0; g < v->groups; g++) {
        int s = slot[g];
        if (s < 0)
            continue;
        slot_lost[s] = lost[g];
        sums[s] = g_malloc((gsize)lost[g] * PAGE);
        for (guint32 r = 0, n = 0; (int)n < lost[g]; r++)
            if (!bad_repair[(guint64)r * v->groups + g]) {
                read_at(v->fd, sums[s] + (gsize)n * PAGE, PAGE,
                        parity_at + ((guint64)r * v->groups + g) * PAGE);
                rows[s][n++] = (int)r;
            }
    }
    total(run->progress, v->blocks * PAGE);
    for (guint64 b = 0; ok && b < v->blocks;) {
        guint64 n = MIN(CHUNK / PAGE, v->blocks - b);
        read_blocks(&run->s, v, b, n, data, NULL);
        Reduce e = {v, data, bad, b, n, slot, sums, rows, slot_lost};
        parallel(reduce_work, &e);
        b += n;
        if (!advance(run->progress, n * PAGE))
            ok = stopped(error);
    }
    source_close(&run->s);
    for (guint32 g = 0; ok && g < v->groups; g++) {
        int s = slot[g], n = s < 0 ? 0 : lost[g], cols[255], i = 0;
        if (s < 0)
            continue;
        for (guint32 c = 0; c < group_size(v, g); c++)
            if (bad[(guint64)c * v->groups + g])
                cols[i++] = (int)c;
        g_autofree guint8 *inverse = g_malloc((gsize)n * (gsize)n);
        rs_invert(rows[s], cols, n, inverse);
        for (i = 0; i < n; i++) {
            guint64 b = (guint64)cols[i] * v->groups + g;
            const Part *p = part_at(v, b);
            File *f = part_file(run, p);
            memset(page, 0, PAGE);
            for (int j = 0; j < n; j++)
                rs_add(page, sums[s] + (gsize)j * PAGE, inverse[i * n + j], PAGE);
            if (!f || !to_be_written(run, f))
                continue;
            if (block_sum(page, PAGE) != v->sums[b])
                f->failed = true;   /* something changed under our hands */
            else
                put_block(run, p, f, b, page);
        }
    }
    for (int s = 0; s < slots; s++)
        g_free(sums[s]);
    g_free(rows);
    return ok;
}

/* ---- the report ----------------------------------------------------------------- */

void repair_report_free(RepairReport *r)
{
    if (r)
        g_ptr_array_unref(r->names);
    g_free(r);
}

static RepairReport *report_new(void)
{
    RepairReport *r = g_new0(RepairReport, 1);
    r->names = g_ptr_array_new_with_free_func(g_free);
    return r;
}

static void note(RepairReport *r, const char *path, const char *what)
{
    if (r->names->len < LISTED)
        g_ptr_array_add(r->names, *path ? g_strdup_printf("%s: %s", path, what)
                                        : g_strdup(what));
}

static void temp_remove(Run *run, const File *f)
{
    const char *name;
    int dir = f->temp ? parent_of(&run->s, f->temp, false, &name) : -1;
    if (dir >= 0)
        unlinkat(dir, name, 0);
}

/* Puts a repaired file in place and gives it back its time and mode. */
static bool file_finish(Run *run, const char *path, File *f)
{
    const Part *p = f->best;
    const char *name;
    if (run->s.fd >= 0)
        return !f->failed;
    if (S_ISLNK(p->mode))
        return !f->failed;
    if (f->state == FILE_MISSING && !p->size && !f->temp)
        close(target_open(run, p, f));      /* an empty file has no blocks */
    if (f->failed || (f->state == FILE_MISSING && !f->temp)) {
        temp_remove(run, f);
        return false;
    }
    int fd = target_open(run, p, f);
    bool ok = fd >= 0 && !ftruncate(fd, (off_t)p->size) && as_before(fd, p) && !fsync(fd);
    if (fd >= 0)
        close(fd);
    if (!ok || !f->temp) {
        temp_remove(run, f);
        return ok;
    }
    /* Unless there is one again. */
    int dir = parent_of(&run->s, path, true, &name);
    g_autofree char *temp = g_path_get_basename(f->temp);
    struct stat st;
    ok = !renameat2(dir, temp, dir, name, RENAME_NOREPLACE) ||
         ((errno == EINVAL || errno == ENOSYS) &&
          fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) && !renameat(dir, temp, dir, name));
    if (!ok)
        temp_remove(run, f);
    return ok;
}

static void finish(Run *run)
{
    GHashTableIter it;
    gpointer path, value;
    RepairReport *r = run->report;
    g_hash_table_iter_init(&it, run->files);
    while (g_hash_table_iter_next(&it, &path, &value)) {
        File *f = value;
        bool gone = f->state == FILE_MISSING;
        r->files += f->best != NULL;
        r->added += !f->best;
        r->changed += f->state == FILE_CHANGED;
        r->damaged += f->state == FILE_DAMAGED;
        r->doubtful += f->state == FILE_DOUBTFUL;
        r->missing += gone;
        if (f->state == FILE_DOUBTFUL && (f->lost || !to_be_written(run, f))) {
            note(r, path, "is different, perhaps on purpose");
        } else if (f->state != FILE_DAMAGED && f->state != FILE_DOUBTFUL && !gone) {
            continue;
        } else if (f->lost) {
            r->hopeless++;
            temp_remove(run, f);
            note(r, path, gone ? "is gone, and too much around it is as well"
                               : "too much of it is damaged");
        } else if (to_be_written(run, f)) {
            bool ok = f->fixed = file_finish(run, path, f);
            r->fixed += ok;
            note(r, path, !ok ? "could not be written"
                          : gone ? "brought back" : "repaired");
        } else {
            note(r, path, gone ? "is gone" : "is damaged");
        }
    }
}

/* ======================================================================== */
/* A folder and its repair data                                              */
/* ======================================================================== */

char *repair_folder(const char *vault_dir)
{
    g_autofree char *dir = g_canonicalize_filename(vault_dir, NULL);
    return g_strconcat(dir, ".repair", NULL);
}

/* All files below the folder, by their relative path. */
static bool scan(int root, const char *below, bool ctimes, GHashTable *files,
                 GError **error)
{
    int fd = openat(root, *below ? below : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                                                    O_NOFOLLOW);
    DIR *d = fd < 0 ? NULL : fdopendir(fd);
    if (!d) {
        int e = errno;
        if (fd >= 0)
            close(fd);
        return fail(error, e, "The vault cannot be read");
    }
    bool ok = true;
    for (struct dirent *de; ok && (de = readdir(d));) {
        struct stat st;
        if (g_str_equal(de->d_name, ".") || g_str_equal(de->d_name, "..") ||
            fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW))
            continue;
        char *path = *below ? g_strconcat(below, "/", de->d_name, NULL)
                            : g_strdup(de->d_name);
        if (S_ISDIR(st.st_mode)) {
            ok = scan(root, path, ctimes, files, error);
            g_free(path);
        } else if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
            File *f = g_new0(File, 1);
            f->here = true;
            f->size = (guint64)st.st_size;
            f->mtime = time_of(&st.st_mtim);
            f->ctime = ctimes ? time_of(&st.st_ctim) : 0;
            f->mode = st.st_mode;
            g_hash_table_insert(files, path, f);
        } else {
            g_free(path);
        }
    }
    closedir(d);
    return ok;
}

static bool open_source(const char *dir, Source *s, GHashTable **files, GError **error)
{
    *s = (Source){.dir = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC), .fd = -1,
                  .open = -1, .parent = -1};
    *files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, file_free);
    if (s->dir < 0)
        return fail(error, errno, "The vault cannot be opened");
    return scan(s->dir, "", keeps_ctime(s->dir), *files, error);
}

/* unreadable, if given, counts files that should be volumes but are not. */
static GPtrArray *load_volumes(const char *folder, guint *unreadable)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(volume_free);
    GDir *d = g_dir_open(folder, 0, NULL);
    for (const char *name; d && (name = g_dir_read_name(d));) {
        g_autofree char *file = g_build_filename(folder, name, NULL);
        struct stat st;
        if (!g_str_has_suffix(name, ".rep"))
            continue;
        int fd = open(file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        Volume *v = fd >= 0 && !fstat(fd, &st)
                        ? volume_open(fd, 0, (guint64)st.st_size, false) : NULL;
        if (v) {
            v->file = g_steal_pointer(&file);
            g_ptr_array_add(a, v);
            continue;
        }
        if (fd >= 0)
            close(fd);
        if (unreadable)
            ++*unreadable;
    }
    if (d)
        g_dir_close(d);
    return a;
}

bool repair_info(const char *vault_dir, guint64 *size, int *percent, gint64 *made)
{
    g_autofree char *folder = repair_folder(vault_dir);
    g_autoptr(GPtrArray) volumes = load_volumes(folder, NULL);
    guint64 sum = 0;
    gint64 newest = 0;
    int p = 0;
    for (guint i = 0; i < volumes->len; i++) {
        const Volume *v = volumes->pdata[i];
        sum += volume_size(v);
        newest = MAX(newest, v->made);
        p = (int)v->percent;
    }
    if (size)
        *size = sum;
    if (percent)
        *percent = p;
    if (made)
        *made = newest;
    return volumes->len > 0;
}

bool repair_remove(const char *vault_dir, GError **error)
{
    g_autofree char *folder = repair_folder(vault_dir);
    GDir *d = g_dir_open(folder, 0, NULL);
    for (const char *name; d && (name = g_dir_read_name(d));) {
        g_autofree char *file = g_build_filename(folder, name, NULL);
        /* Only what we put there. */
        if (g_str_has_suffix(name, ".rep") || g_str_has_suffix(name, ".rep.part") ||
            g_str_equal(name, "README.txt"))
            g_unlink(file);
    }
    if (d)
        g_dir_close(d);
    if (g_rmdir(folder) && errno != ENOENT)
        return fail(error, errno, "The folder with the repair data is still there");
    return true;
}

/* ---- keeping it up to date ----------------------------------------------------------- */

static bool part_current(GHashTable *files, const Part *p)
{
    const File *f = g_hash_table_lookup(files, p->path);
    return f && f->size == p->size && f->mtime == p->mtime && !ctime_newer(f, p) &&
           S_ISLNK(f->mode) == S_ISLNK(p->mode);
}

/* Another size, though nobody wrote to it. */
static bool part_cut(GHashTable *files, const Part *p)
{
    const File *f = g_hash_table_lookup(files, p->path);
    return f && f->size != p->size && f->mtime == p->mtime && f->ctime && p->ctime &&
           f->ctime == p->ctime;
}

static int by_path(gconstpointer a, gconstpointer b)
{
    const Part *x = *(Part *const *)a, *y = *(Part *const *)b;
    int c = strcmp(x->path, y->path);
    return c ? c : x->from < y->from ? -1 : x->from > y->from;
}

static int by_blocks(gconstpointer a, gconstpointer b)
{
    const Volume *x = *(Volume *const *)a, *y = *(Volume *const *)b;
    return x->blocks < y->blocks ? -1 : x->blocks > y->blocks;
}

static Part *part_new(const char *path, const File *f, guint64 from, guint64 len)
{
    Part *p = g_new0(Part, 1);
    p->path = g_strdup(path);
    p->size = f->size;
    p->mtime = f->mtime;
    p->ctime = f->ctime;
    p->mode = f->mode;
    p->from = from;
    p->len = len;
    return p;
}

/* What no kept volume covers. known: paths that some old volume had like this. */
static void uncovered(GHashTable *files, const GPtrArray *kept, GHashTable *known,
                      GPtrArray *hot, GPtrArray *cold)
{
    g_autoptr(GPtrArray) have = g_ptr_array_new();
    GHashTableIter it;
    gpointer path, f;
    for (guint i = 0; i < kept->len; i++) {
        const Volume *v = kept->pdata[i];
        for (guint k = 0; k < v->parts->len; k++)
            g_ptr_array_add(have, v->parts->pdata[k]);
    }
    g_ptr_array_sort(have, by_path);
    g_autoptr(GHashTable) first =
        g_hash_table_new(g_str_hash, g_str_equal);     /* path -> index + 1 */
    for (guint i = have->len; i-- > 0;)
        g_hash_table_insert(first, ((Part *)have->pdata[i])->path, GUINT_TO_POINTER(i + 1));
    g_hash_table_iter_init(&it, files);
    while (g_hash_table_iter_next(&it, &path, &f)) {
        GPtrArray *to = g_hash_table_contains(known, path) ? cold : hot;
        guint i = GPOINTER_TO_UINT(g_hash_table_lookup(first, path));
        guint64 at = 0, size = ((File *)f)->size;
        if (!i && !size) {
            g_ptr_array_add(to, part_new(path, f, 0, 0));
            continue;
        }
        for (; i && i <= have->len; i++) {
            const Part *p = have->pdata[i - 1];
            if (strcmp(p->path, path))
                break;
            if (p->from > at)
                g_ptr_array_add(to, part_new(path, f, at, p->from - at));
            at = MAX(at, p->from + p->len);
        }
        if (at < size)
            g_ptr_array_add(to, part_new(path, f, at, size - at));
    }
    g_ptr_array_sort(hot, by_path);
    g_ptr_array_sort(cold, by_path);
}

static guint64 stream_size(const GPtrArray *parts)
{
    guint64 n = 0;
    for (guint i = 0; i < parts->len; i++)
        n += blocks_of(((Part *)parts->pdata[i])->len) * PAGE;
    return n;
}

/* Distributes the parts among volumes; empties the list. */
static void fill_volumes(GPtrArray *parts, GPtrArray *volumes)
{
    Volume *v = NULL;
    guint64 room = 0;
    for (guint i = 0; i < parts->len; i++) {
        Part *p = parts->pdata[i];
        while (p) {
            guint64 need = blocks_of(p->len) * PAGE;
            Part *rest = NULL;
            /* Full volumes survive larger damage, so only small files are kept in
             * one piece. */
            if (!v || (need > room && (need <= TARGET / 16 || !room))) {
                v = volume_new();
                g_ptr_array_add(volumes, v);
                room = TARGET;
            }
            if (need > room) {
                rest = g_memdup2(p, sizeof *p);
                rest->path = g_strdup(p->path);
                rest->from += room;
                rest->len -= room;
                p->len = room;
                need = room;
            }
            g_ptr_array_add(v->parts, p);
            room -= need;
            p = rest;
        }
    }
    g_ptr_array_set_free_func(parts, NULL);
    g_ptr_array_set_size(parts, 0);
}

/* Files that did not change since have to be the same as back then, or damage
 * would become part of the repair data. */
static bool still_the_same(const GPtrArray *old, const GPtrArray *fresh,
                           GHashTable *files)
{
    g_autoptr(GHashTable) first = g_hash_table_new(g_str_hash, g_str_equal);
    typedef struct { const Volume *v; const Part *p; } Place;
    g_autoptr(GArray) places = g_array_new(FALSE, FALSE, sizeof(Place));
    for (guint i = 0; i < fresh->len; i++) {
        const Volume *v = fresh->pdata[i];
        for (guint k = 0; k < v->parts->len; k++) {
            Place at = {v, v->parts->pdata[k]};
            g_array_append_val(places, at);     /* stretches of a file: in order */
            if (!g_hash_table_contains(first, at.p->path))
                g_hash_table_insert(first, at.p->path, GUINT_TO_POINTER(places->len));
        }
    }
    for (guint i = 0; i < old->len; i++) {
        const Volume *v = old->pdata[i];
        for (guint k = 0; k < v->parts->len; k++) {
            const Part *p = v->parts->pdata[k];
            guint n = GPOINTER_TO_UINT(g_hash_table_lookup(first, p->path));
            if (part_cut(files, p))
                return false;
            if (!n || !part_current(files, p))
                continue;
            for (; n <= places->len; n++) {
                const Place *at = &g_array_index(places, Place, n - 1);
                if (strcmp(at->p->path, p->path))
                    break;
                guint64 from = MAX(at->p->from, p->from);
                guint64 to = MIN(at->p->from + at->p->len, p->from + p->len);
                for (; from < to; from += PAGE)
                    if (at->v->sums[at->p->first + (from - at->p->from) / PAGE] !=
                        v->sums[p->first + (from - p->from) / PAGE])
                        return false;
            }
        }
    }
    return true;
}

static void write_readme(const char *folder, const char *vault_dir)
{
    g_autofree char *file = g_build_filename(folder, "README.txt", NULL);
    g_autofree char *name = g_path_get_basename(vault_dir);
    g_autofree char *text = g_strdup_printf(
        "These files can repair damage in the vault \"%s\" next to this folder.\n"
        "TuxFS made them from the encrypted files, so there is nothing secret in\n"
        "them. The vault works without them, and they can be deleted.\n", name);
    if (!g_file_test(file, G_FILE_TEST_EXISTS))
        g_file_set_contents(file, text, -1, NULL);
}

/* v->file is where it is afterwards. */
static bool write_volume_file(Volume *v, Source *s, const char *folder,
                              const Progress *progress, GError **error)
{
    g_autofree char *file = g_strdup_printf("%s/%08x%08x.rep", folder,
                                            g_random_int(), g_random_int());
    g_autofree char *temp = g_strconcat(file, ".part", NULL);
    int fd = open(temp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0)
        return fail(error, errno, "Repair data cannot be written next to the vault");
    bool ok = volume_write(v, s, fd, 0, progress, error);
    if (ok && fsync(fd))
        ok = fail(error, errno, "Repair data could not be written");
    if (close(fd) && ok)
        ok = fail(error, errno, "Repair data could not be written");
    if (ok && rename(temp, file))
        ok = fail(error, errno, "Repair data could not be written");
    if (ok)
        v->file = g_steal_pointer(&file);
    else
        unlink(temp);
    return ok;
}

static void sync_folder(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
}

bool repair_update(const char *vault_dir, int percent, const Progress *progress,
                   GError **error)
{
    g_autofree char *folder = repair_folder(vault_dir);
    g_autoptr(GHashTable) files = NULL;
    Source s;
    rs_init();
    if (percent < 1 || percent > 100)
        percent = 10;
    if (!open_source(vault_dir, &s, &files, error)) {
        if (s.dir >= 0)
            close(s.dir);
        return false;
    }
    bool ok = true;
    if (g_mkdir(folder, 0755) && errno != EEXIST)
        ok = fail(error, errno, "Repair data cannot be written next to the vault");
    guint unreadable = 0;
    g_autoptr(GPtrArray) old = load_volumes(folder, &unreadable);
    g_autoptr(GPtrArray) kept = g_ptr_array_new(), drop = g_ptr_array_new();
    g_autoptr(GPtrArray) fresh = g_ptr_array_new_with_free_func(volume_free);
    g_autoptr(GPtrArray) hot = g_ptr_array_new_with_free_func(part_free);
    g_autoptr(GPtrArray) cold = g_ptr_array_new_with_free_func(part_free);
    g_autoptr(GHashTable) known = g_hash_table_new(g_str_hash, g_str_equal);
    g_autoptr(GHashTable) taken = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < old->len; i++) {
        Volume *v = old->pdata[i];
        bool current = v->percent == (guint32)percent && !v->bad_pages;
        for (guint k = 0; k < v->parts->len; k++) {
            const Part *p = v->parts->pdata[k];
            g_autofree char *where = g_strdup_printf("%s\n%" G_GUINT64_FORMAT,
                                                     p->path, p->from);
            if (!part_current(files, p) || g_hash_table_contains(taken, where))
                current = false;
            else
                g_hash_table_add(known, p->path);
        }
        for (guint k = 0; current && k < v->parts->len; k++) {
            const Part *p = v->parts->pdata[k];
            g_hash_table_add(taken, g_strdup_printf("%s\n%" G_GUINT64_FORMAT,
                                                    p->path, p->from));
        }
        g_ptr_array_add(current ? kept : drop, v);
    }
    uncovered(files, kept, known, hot, cold);
    guint64 work = stream_size(hot) + stream_size(cold);
    /* Join small volumes, or there would be ever more of them. */
    g_ptr_array_sort(kept, by_blocks);
    guint small = 0;
    while (small < kept->len && ((Volume *)kept->pdata[small])->blocks * PAGE < TARGET / 2)
        small++;
    if ((hot->len || cold->len) ? small > 0 : small > 1) {
        while (kept->len) {
            Volume *v = kept->pdata[0];
            if (v->blocks * PAGE >= TARGET / 2 || work + v->blocks * PAGE > TARGET)
                break;
            work += v->blocks * PAGE;
            g_ptr_array_remove_index(kept, 0);
            g_ptr_array_add(drop, v);
        }
        g_ptr_array_set_size(hot, 0);
        g_ptr_array_set_size(cold, 0);
        uncovered(files, kept, known, hot, cold);
    }
    /* What changes now and then stays apart from what never does. */
    if (stream_size(hot) + stream_size(cold) <= TARGET) {
        for (guint i = 0; i < cold->len; i++)
            g_ptr_array_add(hot, cold->pdata[i]);
        g_ptr_array_set_free_func(cold, NULL);
        g_ptr_array_set_size(cold, 0);
        g_ptr_array_sort(hot, by_path);
    }
    fill_volumes(hot, fresh);
    fill_volumes(cold, fresh);
    work = 0;
    for (guint i = 0; i < fresh->len; i++) {
        volume_plan(fresh->pdata[i], percent);
        work += ((Volume *)fresh->pdata[i])->blocks * PAGE;
    }
    total(progress, work);
    for (guint i = 0; ok && i < fresh->len; i++)
        ok = write_volume_file(fresh->pdata[i], &s, folder, progress, error);
    if (ok && !still_the_same(drop, fresh, files)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "Some files of this vault are damaged. Repair them "
                            "first: the repair data was left as it is.");
        ok = false;
    }
    for (guint i = 0; !ok && i < fresh->len; i++)
        if (((Volume *)fresh->pdata[i])->file)
            unlink(((Volume *)fresh->pdata[i])->file);
    if (ok) {
        /* From here on the new ones count, so the old ones can go. */
        sync_folder(folder);
        for (guint i = 0; i < drop->len; i++)
            unlink(((Volume *)drop->pdata[i])->file);
        GDir *d = unreadable || drop->len ? g_dir_open(folder, 0, NULL) : NULL;
        for (const char *name; d && (name = g_dir_read_name(d));) {
            g_autofree char *file = g_build_filename(folder, name, NULL);
            bool leftover = g_str_has_suffix(name, ".rep.part");
            if (g_str_has_suffix(name, ".rep")) {       /* one nobody can read */
                struct stat st;
                int fd = open(file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
                Volume *v = fd >= 0 && !fstat(fd, &st)
                                ? volume_open(fd, 0, (guint64)st.st_size, false) : NULL;
                leftover = !v;
                if (v)
                    volume_free(v);
                if (fd >= 0)
                    close(fd);
            }
            if (leftover)
                unlink(file);
        }
        if (d)
            g_dir_close(d);
        write_readme(folder, vault_dir);
    }
    source_close(&s);
    close(s.dir);
    return ok;
}

/* ---- looking for damage --------------------------------------------------------------------- */

/* Whether a volume has files that could not be repaired, or not yet. */
static bool still_needed(const Run *run, const Volume *v)
{
    for (guint i = 0; i < v->parts->len; i++) {
        const File *f = g_hash_table_lookup(run->files, ((Part *)v->parts->pdata[i])->path);
        if (f && !f->fixed && f->state != FILE_FINE && f->state != FILE_CHANGED)
            return true;
    }
    return false;
}

RepairReport *repair_run(const char *vault_dir, RepairMode mode,
                         const Progress *progress, GError **error)
{
    g_autofree char *folder = repair_folder(vault_dir);
    Run run = {.mode = mode, .progress = progress, .report = report_new()};
    rs_init();
    bool ok = open_source(vault_dir, &run.s, &run.files, error);
    g_autoptr(GPtrArray) volumes =
        load_volumes(folder, &run.report->bad_volumes);
    if (ok && !volumes->len && run.report->bad_volumes)
        ok = fail(error, EIO, "The repair data is too damaged itself to be of use");
    else if (ok && !volumes->len)
        ok = fail(error, ENOENT, "There is no repair data for this vault");
    /* Which version of each file counts: the one that is there, else the newest. */
    for (guint i = 0; ok && i < volumes->len; i++) {
        const Volume *v = volumes->pdata[i];
        for (guint k = 0; k < v->parts->len; k++) {
            const Part *p = v->parts->pdata[k];
            File *f = g_hash_table_lookup(run.files, p->path);
            if (!f) {
                f = g_new0(File, 1);
                f->state = FILE_MISSING;
                g_hash_table_insert(run.files, g_strdup(p->path), f);
            }
            /* Two points for the same time, one more for the same ctime. */
            int now = !f->here || f->mtime != p->mtime ? 0 : ctime_newer(f, p) ? 2 : 3;
            if (!f->best || now > f->match ||
                (now == f->match && (p->mtime > f->best->mtime ||
                                     (p->mtime == f->best->mtime &&
                                      p->ctime > f->best->ctime)))) {
                f->best = p;
                f->match = now;
            }
        }
    }
    GHashTableIter it;
    gpointer value;
    g_hash_table_iter_init(&it, run.files);
    while (g_hash_table_iter_next(&it, NULL, &value)) {
        File *f = value;
        if (f->here && f->best && f->mtime != f->best->mtime)
            f->state = FILE_CHANGED;
        else if (f->here && f->best && f->size != f->best->size)
            f->state = not_the_same(f);
    }
    guint64 work = 0;
    for (guint i = 0; i < volumes->len; i++)
        work += ((Volume *)volumes->pdata[i])->blocks * PAGE;
    total(progress, work);
    for (guint i = 0; ok && i < volumes->len; i++)
        ok = volume_run(&run, volumes->pdata[i], error);
    if (ok)
        finish(&run);
    /* What is damaged in the repair data is made anew by the next update. */
    for (guint i = 0; ok && mode & REPAIR_FIX && i < volumes->len; i++) {
        const Volume *v = volumes->pdata[i];
        if (v->hurt && !still_needed(&run, v))
            unlink(v->file);
    }
    source_close(&run.s);
    if (run.s.dir >= 0)
        close(run.s.dir);
    g_hash_table_unref(run.files);
    if (!ok)
        g_clear_pointer(&run.report, repair_report_free);
    return run.report;
}

/* ======================================================================== */
/* One file with its repair data at the end                                 */
/* ======================================================================== */

/* The last page: magic, length of what is protected, number of volumes, where
 * each of them starts. If it is damaged, the volumes are looked for. */

#define MOST_VOLUMES ((PAGE - 8 - 20) / 8)

static bool foot_read(int fd, guint64 size, guint64 *payload, GArray *at)
{
    guint8 page[PAGE];
    if (size < PAGE || size % PAGE || read_at(fd, page, PAGE, size - PAGE) != PAGE ||
        memcmp(page, FOOT_MAGIC, 8) || !page_good(page, 0))
        return false;
    In in = {page + 8, page + PAGE - 8, false};
    *payload = get(&in, 8);
    guint32 n = (guint32)get(&in, 4);
    for (guint32 i = 0; at && i < n && i < MOST_VOLUMES; i++) {
        guint64 v = get(&in, 8);
        g_array_append_val(at, v);
    }
    return *payload <= size;
}

/* Goes through the whole file, page by page. */
static bool find_volumes(int fd, guint64 size, guint64 *payload, GArray *at)
{
    g_autofree guint8 *buf = g_malloc(CHUNK);
    for (guint64 off = 0; off < size; off += CHUNK) {
        ssize_t n = read_at(fd, buf, CHUNK, off);
        for (ssize_t k = 0; k + PAGE <= n; k += PAGE) {
            guint64 where = off + (guint64)k;
            if (memcmp(buf + k, HEAD_MAGIC, 8) || !page_good(buf + k, 0))
                continue;
            Volume *v = volume_open(fd, where, 0, true);
            if (!v)
                continue;
            const Part *p = v->parts->pdata[0];
            if (p->size > where) {      /* it protects what comes before it */
                volume_free(v);
                continue;
            }
            g_array_append_val(at, where);
            *payload = p->size;
            k += (ssize_t)MIN(volume_size(v) - PAGE, (guint64)(n - k));
            volume_free(v);
        }
    }
    return at->len > 0;
}

/* The page before the last one is the second head of the last volume, which tells
 * that there is repair data if the last page is damaged. */
static int percent_before_foot(int fd, guint64 size)
{
    guint8 page[PAGE];
    Head h;
    Volume v = {0};
    return size >= 2 * PAGE && read_at(fd, page, PAGE, size - 2 * PAGE) == PAGE &&
                   head_parse(&v, page, &h) ? (int)v.percent : 0;
}

guint64 repair_payload(int fd)
{
    struct stat st;
    guint64 payload;
    g_autoptr(GArray) at = g_array_new(FALSE, FALSE, sizeof(guint64));
    if (fstat(fd, &st))
        return 0;
    guint64 size = (guint64)st.st_size;
    return foot_read(fd, size, &payload, NULL) ||
                   (percent_before_foot(fd, size) && find_volumes(fd, size, &payload, at))
               ? payload : size;
}

int repair_percent_of(int fd)
{
    struct stat st;
    guint64 payload;
    Head h;
    guint8 page[PAGE];
    g_autoptr(GArray) at = g_array_new(FALSE, FALSE, sizeof(guint64));
    if (fstat(fd, &st))
        return 0;
    if (!foot_read(fd, (guint64)st.st_size, &payload, at) || !at->len)
        return percent_before_foot(fd, (guint64)st.st_size);
    Volume v = {0};
    for (guint i = 0; i < at->len; i++)
        if (read_at(fd, page, PAGE, g_array_index(at, guint64, i)) == PAGE &&
            head_parse(&v, page, &h))
            return (int)v.percent;
    return 10;                      /* some, though badly damaged */
}

bool repair_append(int fd, int percent, const Progress *progress, GError **error)
{
    struct stat st;
    rs_init();
    if (fstat(fd, &st))
        return fail(error, errno, "Repair data could not be made");
    guint64 size = (guint64)st.st_size, at = blocks_of(size) * PAGE;
    /* The file may be large enough to need volumes larger than usual. */
    guint64 per = MAX(TARGET, blocks_of(size / MOST_VOLUMES + 1) * PAGE);
    Source s = {.dir = -1, .fd = fd, .len = size, .open = -1, .parent = -1};
    g_autoptr(GByteArray) foot = g_byte_array_new();
    guint32 n = MAX(1, (guint32)((size + per - 1) / per));
    g_byte_array_append(foot, (const guint8 *)FOOT_MAGIC, 8);
    put(foot, size, 8);
    put(foot, n, 4);
    total(progress, size);
    for (guint32 i = 0; i < n; i++) {
        Volume *v = volume_new();
        Part *p = g_new0(Part, 1);
        p->path = g_strdup("");
        p->size = size;
        p->from = i * per;
        p->len = MIN(per, size - p->from);
        g_ptr_array_add(v->parts, p);
        volume_plan(v, percent);
        bool ok = volume_write(v, &s, fd, at, progress, error);
        put(foot, at, 8);
        at += volume_size(v);
        volume_free(v);
        if (!ok)
            return false;
    }
    guint8 page[PAGE] = {0};
    memcpy(page, foot->data, foot->len);
    page_seal(page, 0);
    int r = write_at(fd, page, PAGE, at);
    return !r || fail(error, -r, "Repair data could not be written");
}

void repair_renew(int fd, RepairReport *r, const Progress *progress)
{
    if (!r->bad_volumes || r->hopeless || r->fixed != r->damaged || !r->percent)
        return;
    r->renewed = !ftruncate(fd, (off_t)r->payload) &&
                 repair_append(fd, r->percent, progress, NULL) && !fsync(fd);
}

RepairReport *repair_run_file(int fd, RepairMode mode, const Progress *progress,
                              GError **error)
{
    struct stat st;
    guint64 payload = 0;
    g_autoptr(GArray) at = g_array_new(FALSE, FALSE, sizeof(guint64));
    g_autoptr(GPtrArray) volumes = g_ptr_array_new_with_free_func(volume_free);
    rs_init();
    if (fstat(fd, &st)) {
        fail(error, errno, "The file cannot be read");
        return NULL;
    }
    guint64 size = (guint64)st.st_size;
    bool foot = foot_read(fd, size, &payload, at);
    if (!foot && !find_volumes(fd, size, &payload, at)) {
        fail(error, ENOENT, "There is no repair data in this file");
        return NULL;
    }
    Run run = {.s = {.dir = -1, .fd = fd, .len = payload, .open = -1, .parent = -1},
               .mode = mode,
               .progress = progress, .report = report_new()};
    run.files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, file_free);
    File *f = g_new0(File, 1);
    f->here = true;
    f->size = payload;
    g_hash_table_insert(run.files, g_strdup(""), f);
    run.report->bad_volumes += !foot;
    for (guint i = 0; i < at->len; i++) {
        guint64 from = g_array_index(at, guint64, i);
        guint64 to = i + 1 < at->len ? g_array_index(at, guint64, i + 1) : size - PAGE;
        Volume *v = volume_open(fd, from, foot ? to : 0, true);
        if (!v) {
            run.report->bad_volumes++;
            continue;
        }
        g_ptr_array_add(volumes, v);
        f->best = v->parts->pdata[0];
        run.report->percent = (int)v->percent;
    }
    run.report->payload = payload;
    guint64 work = 0;
    for (guint i = 0; i < volumes->len; i++)
        work += ((Volume *)volumes->pdata[i])->blocks * PAGE;
    total(progress, work);
    bool ok = true;
    for (guint i = 0; ok && i < volumes->len; i++)
        ok = volume_run(&run, volumes->pdata[i], error);
    if (ok)
        finish(&run);
    g_hash_table_unref(run.files);
    if (!ok)
        g_clear_pointer(&run.report, repair_report_free);
    return run.report;
}
