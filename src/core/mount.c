/* TuxFS - shows an open vault, or single files of it, as a folder to every program of this
 * user.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The kernel numbers the files it knows; Node maps such a number to a name in a
 * parent node, and thus to a path in the vault. A few threads read requests
 * from /dev/fuse and answer each one before taking the next. */
#define _GNU_SOURCE
#include "mount.h"

#include "crypto.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <linux/fuse.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#define THREADS         4
#define MAX_WRITE       (1 << 20)
#define BUFFER          (MAX_WRITE + 8192)
#define OUR_MINOR       31          /* Linux 5.4, the newest feature used */
#define CACHE_SECONDS   1

typedef struct Node Node;

/* A name in a folder. Files can have several of them (hard links). */
typedef struct {
    Node *parent, *node;
    char *name;
} Link;

/* What the kernel knows by a number. It stands for an item itself, wherever that is by
 * now: names can also change without the kernel, in TuxFS's own window. */
struct Node {
    uint64_t  id;
    uint64_t  lookups;              /* references the kernel holds */
    guint     children;             /* links with this parent */
    dev_t     dev;
    ino_t     ino;
    mode_t    type;
    GSList   *links;                /* Link*; none once it was deleted */
    GSList   *handles;              /* Handle*: open files */
};

typedef struct {
    Node      *node;
    VaultFile *file;
    gint       refs;
} Handle;

typedef struct {
    GMutex     lock;
    GPtrArray *entries;             /* VaultEntry*, read when offset is 0 */
} DirHandle;

struct Mount {
    Vault        *v;
    char         *folder;
    gint64        since;            /* in seconds since 1970 */
    bool          made_folder;
    int           fd, stop;         /* /dev/fuse; eventfd */
    GThread      *threads[THREADS];
    GSubprocess  *watcher;
    MountLostFunc lost;
    gpointer      data;
    gint          stopping, gone;
    uid_t         uid;
    gid_t         gid;

    GMutex        nodes_lock;       /* protects everything about nodes */
    GHashTable   *by_id;            /* uint64_t* -> Node* */
    GHashTable   *by_name;          /* Link* set, by parent and name */
    GHashTable   *by_ino;           /* Node* set, by device and inode */
    uint64_t      next_id;
    /* Held for reading while a path is in use, for writing while names change. */
    GRWLock       names;

    char         *top;              /* the vault's folder that is shown; "": all of it */
    /* If it is for single files: names in that folder that can be seen, and the programs
     * that had something open, by their number and with the time they were started. */
    GHashTable   *only, *users;
    bool          unknown_user;     /* one in a container, which has no number here */
    guint         open_files;
};

/* ======================================================================== */
/* Nodes                                                                     */
/* ======================================================================== */

static guint name_hash(gconstpointer p)
{
    const Link *l = p;
    return g_str_hash(l->name) * 31 + (guint)l->parent->id;
}

static gboolean name_equal(gconstpointer a, gconstpointer b)
{
    const Link *x = a, *y = b;
    return x->parent == y->parent && g_str_equal(x->name, y->name);
}

static guint ino_hash(gconstpointer p)
{
    const Node *n = p;
    uint64_t h = (uint64_t)n->ino * UINT64_C(0x9e3779b97f4a7c15) ^ n->dev;
    return (guint)(h >> 32);
}

static gboolean ino_equal(gconstpointer a, gconstpointer b)
{
    const Node *x = a, *y = b;
    return x->ino == y->ino && x->dev == y->dev;
}

static Node *node_by_id(Mount *m, uint64_t id)
{
    return g_hash_table_lookup(m->by_id, &id);
}

static Link *link_find(Mount *m, Node *parent, const char *name)
{
    Link key = {.parent = parent, .name = (char *)name};
    return parent ? g_hash_table_lookup(m->by_name, &key) : NULL;
}

static void link_add(Mount *m, Node *parent, const char *name, Node *n)
{
    Link *l = g_new(Link, 1);
    *l = (Link){parent, n, g_strdup(name)};
    n->links = g_slist_prepend(n->links, l);
    parent->children++;
    g_hash_table_add(m->by_name, l);
}

static void node_release(Mount *m, Node *n);

/* May free the parent, but not the node. */
static void link_remove(Mount *m, Link *l)
{
    Node *parent = l->parent;
    g_hash_table_remove(m->by_name, l);
    l->node->links = g_slist_remove(l->node->links, l);
    g_free(l->name);
    g_free(l);
    parent->children--;
    node_release(m, parent);
}

/* Frees a node that nobody needs anymore. */
static void node_release(Mount *m, Node *n)
{
    if (n->id == FUSE_ROOT_ID || n->lookups || n->children || n->handles)
        return;
    while (n->links)
        link_remove(m, n->links->data);
    if (g_hash_table_lookup(m->by_ino, n) == n)
        g_hash_table_remove(m->by_ino, n);
    g_hash_table_remove(m->by_id, &n->id);
    g_free(n);
}

static Node *node_above(const Node *n)
{
    return n->links ? ((Link *)n->links->data)->parent : NULL;
}

/* Path of a node, optionally of an item inside it. NULL if it was deleted. */
static char *node_path(Mount *m, uint64_t id, const char *child)
{
    g_mutex_lock(&m->nodes_lock);
    Node *n = node_by_id(m, id);
    char *path = n ? g_strdup(child ? child : "") : NULL;
    for (; path && n->id != FUSE_ROOT_ID; n = node_above(n)) {
        char *longer = n->links ? g_strconcat(((Link *)n->links->data)->name,
                                              *path ? "/" : "", path, NULL)
                                : NULL;
        g_free(path);
        path = longer;
        if (!path)
            break;
    }
    g_mutex_unlock(&m->nodes_lock);
    if (path) {
        char *full = *path || !*m->top ? g_strconcat(m->top, "/", path, NULL)
                                       : g_strdup(m->top);
        g_free(path);
        path = full;
    }
    return path;
}

/* The node for an item just found under this name. 0 if there cannot be one: then the
 * kernel has to start again from the top, as folders have moved. */
static uint64_t node_lookup(Mount *m, uint64_t parent_id, const char *name,
                            const struct stat *st)
{
    Node key = {.dev = st->st_dev, .ino = st->st_ino};
    g_mutex_lock(&m->nodes_lock);
    Node *parent = node_by_id(m, parent_id);
    Node *n = g_hash_table_lookup(m->by_ino, &key);
    if (n && n->type != (st->st_mode & S_IFMT)) {
        g_hash_table_remove(m->by_ino, n);  /* deleted, and its number used again */
        n = NULL;
    }
    for (Node *up = parent; n && up; up = node_above(up))
        if (up == n)
            parent = NULL;
    if (!parent) {
        g_mutex_unlock(&m->nodes_lock);
        return 0;
    }
    Link *l = link_find(m, parent, name);
    if (!n) {
        n = g_new0(Node, 1);
        n->id = m->next_id++;
        n->dev = st->st_dev;
        n->ino = st->st_ino;
        n->type = st->st_mode & S_IFMT;
        g_hash_table_insert(m->by_id, &n->id, n);
        g_hash_table_add(m->by_ino, n);
    }
    n->lookups++;
    parent->lookups++;                      /* it has to outlive the changes */
    if (l && l->node != n) {
        link_remove(m, l);                  /* something else was here before */
        l = NULL;
    }
    if (!l) {
        /* With a single name, it can only have been renamed. */
        while (n->links && (S_ISDIR(st->st_mode) || st->st_nlink < 2))
            link_remove(m, n->links->data);
        link_add(m, parent, name, n);
    }
    parent->lookups--;
    uint64_t id = n->id;
    g_mutex_unlock(&m->nodes_lock);
    return id;
}

/* Whether the item that a path leads to is still the one the node stands for. */
static bool node_is(Mount *m, uint64_t id, const struct stat *st)
{
    g_mutex_lock(&m->nodes_lock);
    const Node *n = node_by_id(m, id);
    bool same = n && (id == FUSE_ROOT_ID ||
                      (n->dev == st->st_dev && n->ino == st->st_ino));
    g_mutex_unlock(&m->nodes_lock);
    return same;
}

static void node_forget(Mount *m, uint64_t id, uint64_t count)
{
    g_mutex_lock(&m->nodes_lock);
    Node *n = node_by_id(m, id);
    if (n && id != FUSE_ROOT_ID) {
        n->lookups -= MIN(n->lookups, count);
        node_release(m, n);
    }
    g_mutex_unlock(&m->nodes_lock);
}

static void node_removed(Mount *m, uint64_t parent_id, const char *name)
{
    g_mutex_lock(&m->nodes_lock);
    Link *l = link_find(m, node_by_id(m, parent_id), name);
    if (l)
        link_remove(m, l);
    g_mutex_unlock(&m->nodes_lock);
}

/* Gives a link another place, which has to be free. */
static void link_move(Mount *m, Link *l, Node *parent, const char *name)
{
    Node *old = l->parent;
    g_hash_table_remove(m->by_name, l);
    g_free(l->name);
    l->name = g_strdup(name);
    l->parent = parent;
    parent->children++;
    g_hash_table_add(m->by_name, l);
    old->children--;
    node_release(m, old);
}

static void node_renamed(Mount *m, uint64_t from_id, const char *from,
                         uint64_t to_id, const char *to, bool exchange)
{
    g_mutex_lock(&m->nodes_lock);
    Node *here = node_by_id(m, from_id), *there = node_by_id(m, to_id);
    Link *a = link_find(m, here, from), *b = link_find(m, there, to);
    if (here && there && a != b) {
        if (exchange && a && b) {
            /* By way of a name that no item can have. */
            link_move(m, a, here, "/");
            link_move(m, b, here, from);
        } else if (exchange && b) {
            link_move(m, b, here, from);
        } else if (b) {
            link_remove(m, b);
        }
        if (a)
            link_move(m, a, there, to);
    }
    g_mutex_unlock(&m->nodes_lock);
}

/* ======================================================================== */
/* Single files                                                              */
/* ======================================================================== */

/* Whether programs may know that there is something with this name. */
static bool can_see(Mount *m, uint64_t parent, const char *name)
{
    if (!m->only || parent != FUSE_ROOT_ID)
        return true;
    g_mutex_lock(&m->nodes_lock);
    const bool yes = g_hash_table_contains(m->only, name);
    g_mutex_unlock(&m->nodes_lock);
    return yes;
}

/* What programs add can be seen from then on: many save to a new file, which then takes the
 * place of the old one. */
static void set_seen(Mount *m, uint64_t parent, const char *name, bool seen)
{
    if (!m->only || parent != FUSE_ROOT_ID)
        return;
    g_mutex_lock(&m->nodes_lock);
    if (seen)
        g_hash_table_add(m->only, g_strdup(name));
    else
        g_hash_table_remove(m->only, name);
    g_mutex_unlock(&m->nodes_lock);
}

/* Services that look into files, or pass them on, and never end. */
static bool is_service(const char *name)
{
    static const char *const known[] = {
        "xdg-desktop-por", "gvfsd", "kioworker", "kiod", "kded", "kactivitymanag",
        "plasmashell", "gnome-shell", "tumblerd", "baloo", "tracker-", "localsearch"};
    for (size_t i = 0; i < G_N_ELEMENTS(known); i++)
        if (g_str_has_prefix(name, known[i]))
            return true;
    return false;
}

/* When a process was started, in ticks since the computer was. 0: there is none (any more).
 * name may be NULL. */
static guint64 process_start(int pid, char **name)
{
    char path[32];
    g_autofree char *stat = NULL;
    g_snprintf(path, sizeof path, "/proc/%d/stat", pid);
    /* PID (NAME) STATE ..., and the name can have anything in it. */
    char *begin = g_file_get_contents(path, &stat, NULL, NULL) ? strchr(stat, '(') : NULL;
    char *end = begin ? strrchr(begin, ')') : NULL;
    if (!end || end[1] != ' ' || end[2] == 'Z')
        return 0;
    if (name)
        *name = g_strndup(begin + 1, (gsize)(end - begin - 1));
    end++;
    for (int i = 0; end && i < 19; i++)
        end = strchr(end + 1, ' ');
    return end ? g_ascii_strtoull(end + 1, NULL, 10) : 0;
}

/* The kernel tells the number of the thread that opens something. */
static void note_user(Mount *m, uint32_t thread)
{
    char path[32];
    g_autofree char *status = NULL;
    if (!m->only)
        return;
    g_snprintf(path, sizeof path, "/proc/%u/status", thread);
    const char *line = thread && g_file_get_contents(path, &status, NULL, NULL)
                           ? strstr(status, "\nTgid:") : NULL;
    const int pid = line ? atoi(line + 6) : 0;
    g_autofree char *name = NULL;
    const guint64 start = pid ? process_start(pid, &name) : 0;
    if (pid == getpid() || (name && is_service(name)))
        return;
    /* This one reads for programs in a sandbox, and does not tell whether they still run. */
    const bool deputy = name && g_str_equal(name, "xdg-document-po");
    g_mutex_lock(&m->nodes_lock);
    if (start && !deputy)
        g_hash_table_insert(m->users, GINT_TO_POINTER(pid), g_memdup2(&start, sizeof start));
    else
        m->unknown_user = true;
    g_mutex_unlock(&m->nodes_lock);
}

MountUse mount_use(Mount *m)
{
    GHashTableIter it;
    gpointer pid, start;
    g_mutex_lock(&m->nodes_lock);
    MountUse use = !m->only || m->unknown_user || m->open_files ? MOUNT_IN_USE
                   : g_hash_table_size(m->users)                ? MOUNT_DONE : MOUNT_UNUSED;
    if (use == MOUNT_DONE)
        for (g_hash_table_iter_init(&it, m->users);
             use == MOUNT_DONE && g_hash_table_iter_next(&it, &pid, &start);)
            if (process_start(GPOINTER_TO_INT(pid), NULL) == *(const guint64 *)start)
                use = MOUNT_IN_USE;
    g_mutex_unlock(&m->nodes_lock);
    return use;
}

/* ======================================================================== */
/* Answers                                                                   */
/* ======================================================================== */

static void reply(Mount *m, uint64_t unique, int error, const void *data,
                  size_t len)
{
    struct fuse_out_header h = {(uint32_t)(sizeof h + len), error, unique};
    struct iovec iov[2] = {{&h, sizeof h}, {(void *)data, len}};
    /* ENOENT means the caller was interrupted and no longer cares. */
    while (writev(m->fd, iov, len ? 2 : 1) < 0 && errno == EINTR)
        ;
}

static void reply_error(Mount *m, uint64_t unique, int r)
{
    /* The caller must not see the vault's internal ENODEV as a dead mount. */
    reply(m, unique, r == -ENODEV ? -EIO : r, NULL, 0);
}

static void fill_attr(const Mount *m, const struct stat *st, struct fuse_attr *a)
{
    *a = (struct fuse_attr){
        .ino = st->st_ino,
        .size = (uint64_t)st->st_size,
        .blocks = (uint64_t)st->st_blocks,
        .atime = (uint64_t)st->st_atim.tv_sec,
        .mtime = (uint64_t)st->st_mtim.tv_sec,
        .ctime = (uint64_t)st->st_ctim.tv_sec,
        .atimensec = (uint32_t)st->st_atim.tv_nsec,
        .mtimensec = (uint32_t)st->st_mtim.tv_nsec,
        .ctimensec = (uint32_t)st->st_ctim.tv_nsec,
        .mode = st->st_mode,
        .nlink = (uint32_t)st->st_nlink,
        /* A vault made on a phone carries the phone's user ids. Only this user
         * can enter the folder, so everything in it is theirs. */
        .uid = m->uid,
        .gid = m->gid,
        .blksize = 4096,
    };
}

/* Stats path, hands out a node for it and fills the answer in. */
static int make_entry(Mount *m, uint64_t parent, const char *name,
                      const char *path, struct fuse_entry_out *out)
{
    struct stat st;
    int r = vault_stat(m->v, path, &st);
    if (r)
        return r;
    memset(out, 0, sizeof *out);
    out->nodeid = node_lookup(m, parent, name, &st);
    if (!out->nodeid)
        return -ESTALE;
    out->entry_valid = out->attr_valid = CACHE_SECONDS;
    fill_attr(m, &st, &out->attr);
    return 0;
}

static void reply_entry(Mount *m, uint64_t unique, uint64_t parent,
                        const char *name, const char *path)
{
    struct fuse_entry_out out;
    int r = make_entry(m, parent, name, path, &out);
    if (r)
        reply_error(m, unique, r);
    else
        reply(m, unique, 0, &out, sizeof out);
}

/* For something that was just made, unless r says that it was not. */
static void reply_made(Mount *m, uint64_t unique, int r, uint64_t parent, const char *name,
                       const char *path)
{
    if (r) {
        reply_error(m, unique, r);
        return;
    }
    set_seen(m, parent, name, true);
    reply_entry(m, unique, parent, name, path);
}

/* ======================================================================== */
/* Requests                                                                  */
/* ======================================================================== */

static void handle_unref(Handle *h)
{
    if (g_atomic_int_dec_and_test(&h->refs)) {
        vault_file_close(h->file);
        g_free(h);
    }
}

/* An open file is asked itself: it may have another path by now, or none, and there may
 * be something else where it was. */
static int stat_node(Mount *m, uint64_t id, const char *path, VaultFile *file,
                     struct stat *st)
{
    Handle *h = NULL;
    if (file)
        return vault_file_stat(file, st);
    g_mutex_lock(&m->nodes_lock);
    Node *n = node_by_id(m, id);
    if (n && n->handles) {
        h = n->handles->data;
        g_atomic_int_inc(&h->refs);
    }
    g_mutex_unlock(&m->nodes_lock);
    if (h) {
        int r = vault_file_stat(h->file, st);
        handle_unref(h);
        return r;
    }
    int r = path ? vault_stat(m->v, path, st) : -ENOENT;
    return r ? r : node_is(m, id, st) ? 0 : -ESTALE;
}

static void reply_attr(Mount *m, uint64_t unique, uint64_t id, const char *path,
                       VaultFile *file)
{
    struct fuse_attr_out out = {.attr_valid = CACHE_SECONDS};
    struct stat st;
    int r = stat_node(m, id, path, file, &st);
    if (r) {
        reply_error(m, unique, r);
        return;
    }
    fill_attr(m, &st, &out.attr);
    reply(m, unique, 0, &out, sizeof out);
}

/* Opens what the node stands for, and nothing else that has taken its place. */
static int open_node(Mount *m, uint64_t id, const char *path, int flags,
                     VaultFile **file)
{
    struct stat st;
    int r = path ? vault_file_open(m->v, path, flags, 0, file) : -ENOENT;
    if (r)
        return r;
    r = vault_file_stat(*file, &st);
    if (!r && !node_is(m, id, &st))
        r = -ESTALE;
    if (r) {
        vault_file_close(*file);
        *file = NULL;
    }
    return r;
}

static int set_size(Mount *m, uint64_t id, const char *path, VaultFile *file,
                    uint64_t size)
{
    VaultFile *f = file;
    int r = 0;
    if (!f)
        r = open_node(m, id, path, O_WRONLY, &f);
    if (!r)
        r = vault_file_truncate(f, (off_t)size);
    if (f && !file) {
        int c = vault_file_close(f);
        r = r ? r : c;
    }
    return r;
}

static void do_setattr(Mount *m, uint64_t unique, uint64_t id, const char *path,
                       const struct fuse_setattr_in *in)
{
    VaultFile *file = in->valid & FATTR_FH
                          ? ((Handle *)(uintptr_t)in->fh)->file : NULL;
    int r = 0;
    if (in->valid & FATTR_SIZE)
        r = set_size(m, id, path, file, in->size);
    if (!r && (in->valid & FATTR_MODE))
        r = path ? vault_chmod(m->v, path, in->mode) : 0;
    /* Ownership is not ours to give away; asking for what is shown is fine. */
    if (!r && (((in->valid & FATTR_UID) && in->uid != m->uid) ||
               ((in->valid & FATTR_GID) && in->gid != m->gid)))
        r = -EPERM;
    if (!r && (in->valid & (FATTR_ATIME | FATTR_MTIME | FATTR_ATIME_NOW |
                            FATTR_MTIME_NOW)) && path) {
        struct timespec ts[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
        if (in->valid & FATTR_ATIME)
            ts[0] = (struct timespec){(time_t)in->atime, in->atimensec};
        if (in->valid & FATTR_MTIME)
            ts[1] = (struct timespec){(time_t)in->mtime, in->mtimensec};
        if (in->valid & FATTR_ATIME_NOW)
            ts[0].tv_nsec = UTIME_NOW;
        if (in->valid & FATTR_MTIME_NOW)
            ts[1].tv_nsec = UTIME_NOW;
        r = vault_utimens(m->v, path, ts);
    }
    if (r)
        reply_error(m, unique, r);
    else
        reply_attr(m, unique, id, path, file);
}

static Handle *handle_new(Mount *m, uint64_t id, VaultFile *file)
{
    Handle *h = g_new0(Handle, 1);
    h->refs = 1;
    h->file = file;
    g_mutex_lock(&m->nodes_lock);
    m->open_files++;
    h->node = node_by_id(m, id);
    if (h->node)
        h->node->handles = g_slist_prepend(h->node->handles, h);
    g_mutex_unlock(&m->nodes_lock);
    return h;
}

static void handle_free(Mount *m, Handle *h)
{
    g_mutex_lock(&m->nodes_lock);
    m->open_files--;
    if (h->node) {
        h->node->handles = g_slist_remove(h->node->handles, h);
        node_release(m, h->node);
    }
    g_mutex_unlock(&m->nodes_lock);
    handle_unref(h);
}

static void do_open(Mount *m, uint64_t unique, uint64_t id, const char *path,
                    uint32_t flags)
{
    VaultFile *file;
    int r = open_node(m, id, path, (int)flags & O_ACCMODE, &file);
    if (r) {
        reply_error(m, unique, r);
        return;
    }
    struct fuse_open_out out = {.fh = (uintptr_t)handle_new(m, id, file)};
    reply(m, unique, 0, &out, sizeof out);
}

static void do_create(Mount *m, uint64_t unique, uint64_t parent,
                      const char *name, const char *path,
                      const struct fuse_create_in *in)
{
    struct {
        struct fuse_entry_out entry;
        struct fuse_open_out open;
    } out = {0};
    VaultFile *file;
    int flags = (int)in->flags & (O_ACCMODE | O_EXCL | O_TRUNC);
    /* Not over something that is hidden from the program. */
    if (!can_see(m, parent, name))
        flags |= O_EXCL;
    int r = vault_file_open(m->v, path, flags | O_CREAT, in->mode, &file);
    if (!r && (r = make_entry(m, parent, name, path, &out.entry)))
        vault_file_close(file);
    if (r) {
        reply_error(m, unique, r);
        return;
    }
    set_seen(m, parent, name, true);
    out.open.fh = (uintptr_t)handle_new(m, out.entry.nodeid, file);
    reply(m, unique, 0, &out, sizeof out);
}

static void do_mknod(Mount *m, uint64_t unique, uint64_t parent,
                     const char *name, const char *path, uint32_t mode)
{
    VaultFile *file;
    int r = S_ISREG(mode) ? vault_file_open(m->v, path,
                                            O_WRONLY | O_CREAT | O_EXCL,
                                            mode & 07777, &file)
                          : -EPERM;
    if (!r)
        r = vault_file_close(file);
    reply_made(m, unique, r, parent, name, path);
}

static void do_read(Mount *m, uint64_t unique, const struct fuse_read_in *in,
                    uint8_t *buf)
{
    VaultFile *file = ((Handle *)(uintptr_t)in->fh)->file;
    size_t done = 0, want = MIN(in->size, BUFFER);
    while (done < want) {
        ssize_t n = vault_file_read(file, buf + done, want - done,
                                    (off_t)(in->offset + done));
        if (n < 0 && !done) {
            reply_error(m, unique, (int)n);
            return;
        }
        if (n <= 0)
            break;
        done += (size_t)n;
    }
    reply(m, unique, 0, buf, done);
}

static void do_write(Mount *m, uint64_t unique, const struct fuse_write_in *in,
                     const uint8_t *data)
{
    VaultFile *file = ((Handle *)(uintptr_t)in->fh)->file;
    size_t done = 0;
    while (done < in->size) {
        ssize_t n = vault_file_write(file, data + done, in->size - done,
                                     (off_t)(in->offset + done));
        if (n < 0 && !done) {
            reply_error(m, unique, (int)n);
            return;
        }
        if (n <= 0)
            break;
        done += (size_t)n;
    }
    struct fuse_write_out out = {.size = (uint32_t)done};
    reply(m, unique, 0, &out, sizeof out);
}

static size_t add_dirent(uint8_t *buf, size_t used, size_t size, uint64_t next,
                         const char *name, const struct stat *st)
{
    size_t len = strlen(name);
    size_t entry = FUSE_NAME_OFFSET + len, padded = FUSE_DIRENT_ALIGN(entry);
    if (used + padded > size)
        return 0;
    struct fuse_dirent *d = (struct fuse_dirent *)(buf + used);
    d->ino = st->st_ino ? st->st_ino : 1;
    d->off = next;
    d->namelen = (uint32_t)len;
    d->type = IFTODT(st->st_mode);
    memcpy(buf + used + FUSE_NAME_OFFSET, name, len);
    memset(buf + used + entry, 0, padded - entry);
    return padded;
}

static void do_readdir(Mount *m, uint64_t unique, uint64_t id,
                       const struct fuse_read_in *in, uint8_t *buf)
{
    static const struct stat dot = {.st_mode = S_IFDIR};
    DirHandle *h = (DirHandle *)(uintptr_t)in->fh;
    size_t size = MIN(in->size, BUFFER), used = 0;
    int r = 0;
    g_mutex_lock(&h->lock);
    /* The start of the first pass, or rewinddir(), which has to show files that
     * were added since opendir(). */
    if (in->offset == 0 || !h->entries) {
        g_rw_lock_reader_lock(&m->names);
        g_autofree char *path = node_path(m, id, NULL);
        GPtrArray *fresh = NULL;
        r = path ? vault_list(m->v, path, false, &fresh) : -ENOENT;
        g_rw_lock_reader_unlock(&m->names);
        if (!r) {
            g_clear_pointer(&h->entries, g_ptr_array_unref);
            h->entries = fresh;
        }
    }
    for (uint64_t i = in->offset; !r && i < h->entries->len + 2; i++) {
        const VaultEntry *e = i < 2 ? NULL : h->entries->pdata[i - 2];
        if (e && !can_see(m, id, e->name))
            continue;
        size_t n = add_dirent(buf, used, size, i + 1,
                              e ? e->name : i ? ".." : ".", e ? &e->st : &dot);
        if (!n)
            break;
        used += n;
    }
    g_mutex_unlock(&h->lock);
    if (r)
        reply_error(m, unique, r);
    else
        reply(m, unique, 0, buf, used);
}

static void do_opendir(Mount *m, uint64_t unique, const char *path)
{
    struct stat st;
    int r = path ? vault_stat(m->v, path, &st) : -ENOENT;
    if (!r && !S_ISDIR(st.st_mode))
        r = -ENOTDIR;
    if (r) {
        reply_error(m, unique, r);
        return;
    }
    DirHandle *h = g_new0(DirHandle, 1);
    g_mutex_init(&h->lock);
    struct fuse_open_out out = {.fh = (uintptr_t)h};
    reply(m, unique, 0, &out, sizeof out);
}

static void do_statfs(Mount *m, uint64_t unique)
{
    struct statvfs s;
    struct fuse_statfs_out out = {0};
    int r = vault_statvfs(m->v, &s);
    if (r) {
        reply_error(m, unique, r);
        return;
    }
    out.st = (struct fuse_kstatfs){
        .blocks = s.f_blocks, .bfree = s.f_bfree, .bavail = s.f_bavail,
        .files = s.f_files, .ffree = s.f_ffree, .bsize = (uint32_t)s.f_bsize,
        .namelen = 255, .frsize = (uint32_t)s.f_frsize};
    reply(m, unique, 0, &out, sizeof out);
}

static void do_init(Mount *m, uint64_t unique, const struct fuse_init_in *in)
{
    const uint32_t want = FUSE_ASYNC_READ | FUSE_BIG_WRITES |
                          FUSE_AUTO_INVAL_DATA | FUSE_PARALLEL_DIROPS |
                          FUSE_MAX_PAGES;
    struct fuse_init_out out = {
        .major = FUSE_KERNEL_VERSION,
        .minor = MIN(in->minor, OUR_MINOR),
        .max_readahead = in->max_readahead,
        .flags = in->flags & want,
        .max_background = 16,
        .congestion_threshold = 12,
        .max_write = MAX_WRITE,
        .time_gran = 1,
        .max_pages = MAX_WRITE / 4096,
    };
    if (in->major != FUSE_KERNEL_VERSION || in->minor < 23) {
        reply(m, unique, -EPROTO, NULL, 0);
        return;
    }
    reply(m, unique, 0, &out, sizeof out);
}

static void do_rename(Mount *m, uint64_t unique, uint64_t from_id,
                      uint64_t to_id, uint32_t flags, const char *from,
                      const char *to)
{
    g_rw_lock_writer_lock(&m->names);
    g_autofree char *a = node_path(m, from_id, from);
    g_autofree char *b = node_path(m, to_id, to);
    const bool exchange = flags & RENAME_EXCHANGE, seen = can_see(m, to_id, to);
    int r = a && b && can_see(m, from_id, from) && (seen || !exchange) ? 0 : -ENOENT;
    if (!r)
        r = vault_rename(m->v, a, b, seen ? flags : flags | RENAME_NOREPLACE);
    if (!r) {
        node_renamed(m, from_id, from, to_id, to, exchange);
        if (!exchange)
            set_seen(m, from_id, from, false);
        set_seen(m, to_id, to, true);
    }
    g_rw_lock_writer_unlock(&m->names);
    reply_error(m, unique, r);
}

static void do_remove(Mount *m, uint64_t unique, uint64_t parent,
                      const char *name, bool dir)
{
    g_rw_lock_writer_lock(&m->names);
    g_autofree char *path = node_path(m, parent, name);
    int r = !path || !can_see(m, parent, name) ? -ENOENT
            : dir                              ? vault_rmdir(m->v, path)
                                               : vault_unlink(m->v, path);
    if (!r) {
        node_removed(m, parent, name);
        set_seen(m, parent, name, false);
    }
    g_rw_lock_writer_unlock(&m->names);
    reply_error(m, unique, r);
}

/* Requests that act on a path; the caller holds the names lock. */
static void with_path(Mount *m, const struct fuse_in_header *h, const void *arg)
{
    uint64_t u = h->unique;
    const char *name = NULL;
    switch (h->opcode) {
    case FUSE_LOOKUP:  name = arg; break;
    case FUSE_SYMLINK: name = arg; break;
    case FUSE_MKDIR:   name = (const char *)arg + sizeof(struct fuse_mkdir_in); break;
    case FUSE_MKNOD:   name = (const char *)arg + sizeof(struct fuse_mknod_in); break;
    case FUSE_CREATE:  name = (const char *)arg + sizeof(struct fuse_create_in); break;
    case FUSE_LINK:    name = (const char *)arg + sizeof(struct fuse_link_in); break;
    }
    g_autofree char *path = node_path(m, h->nodeid, name);
    if (name && !path) {
        reply_error(m, u, -ENOENT);
        return;
    }
    if (name && strlen(name) > 255) {
        reply_error(m, u, -ENAMETOOLONG);
        return;
    }
    int r;
    switch (h->opcode) {
    case FUSE_LOOKUP:
        if (can_see(m, h->nodeid, name))
            reply_entry(m, u, h->nodeid, name, path);
        else
            reply_error(m, u, -ENOENT);
        break;
    case FUSE_GETATTR: {
        const struct fuse_getattr_in *in = arg;
        reply_attr(m, u, h->nodeid, path, in->getattr_flags & FUSE_GETATTR_FH
                                              ? ((Handle *)(uintptr_t)in->fh)->file
                                              : NULL);
        break;
    }
    case FUSE_SETATTR:
        do_setattr(m, u, h->nodeid, path, arg);
        break;
    case FUSE_READLINK: {
        g_autofree char *target = NULL;
        r = path ? vault_readlink(m->v, path, &target) : -ENOENT;
        if (r)
            reply_error(m, u, r);
        else
            reply(m, u, 0, target, strlen(target));
        break;
    }
    case FUSE_SYMLINK:
        r = vault_symlink(m->v, name + strlen(name) + 1, path);
        reply_made(m, u, r, h->nodeid, name, path);
        break;
    case FUSE_MKDIR:
        r = vault_mkdir(m->v, path, ((const struct fuse_mkdir_in *)arg)->mode);
        reply_made(m, u, r, h->nodeid, name, path);
        break;
    case FUSE_MKNOD:
        do_mknod(m, u, h->nodeid, name, path,
                 ((const struct fuse_mknod_in *)arg)->mode);
        break;
    case FUSE_CREATE:
        note_user(m, h->pid);
        do_create(m, u, h->nodeid, name, path, arg);
        break;
    case FUSE_LINK: {
        uint64_t old = ((const struct fuse_link_in *)arg)->oldnodeid;
        g_autofree char *from = node_path(m, old, NULL);
        r = from ? vault_link(m->v, from, path) : -ENOENT;
        reply_made(m, u, r, h->nodeid, name, path);
        break;
    }
    case FUSE_OPEN:
        note_user(m, h->pid);
        do_open(m, u, h->nodeid, path, ((const struct fuse_open_in *)arg)->flags);
        break;
    case FUSE_OPENDIR:
        do_opendir(m, u, path);
        break;
    }
}

/* arg is NUL-terminated by the caller. */
static void handle_request(Mount *m, const struct fuse_in_header *h,
                           const void *arg, uint8_t *scratch)
{
    uint64_t u = h->unique;
    switch (h->opcode) {
    case FUSE_LOOKUP: case FUSE_GETATTR: case FUSE_SETATTR: case FUSE_READLINK:
    case FUSE_SYMLINK: case FUSE_MKDIR: case FUSE_MKNOD: case FUSE_CREATE:
    case FUSE_LINK: case FUSE_OPEN: case FUSE_OPENDIR:
        g_rw_lock_reader_lock(&m->names);
        with_path(m, h, arg);
        g_rw_lock_reader_unlock(&m->names);
        break;
    case FUSE_UNLINK:
    case FUSE_RMDIR:
        do_remove(m, u, h->nodeid, arg, h->opcode == FUSE_RMDIR);
        break;
    case FUSE_RENAME: {
        const char *from = (const char *)arg + sizeof(struct fuse_rename_in);
        do_rename(m, u, h->nodeid, ((const struct fuse_rename_in *)arg)->newdir,
                  0, from, from + strlen(from) + 1);
        break;
    }
    case FUSE_RENAME2: {
        const struct fuse_rename2_in *in = arg;
        const char *from = (const char *)arg + sizeof *in;
        do_rename(m, u, h->nodeid, in->newdir, in->flags, from,
                  from + strlen(from) + 1);
        break;
    }
    case FUSE_READ:
        do_read(m, u, arg, scratch);
        break;
    case FUSE_WRITE:
        do_write(m, u, arg, (const uint8_t *)arg + sizeof(struct fuse_write_in));
        break;
    case FUSE_READDIR:
        do_readdir(m, u, h->nodeid, arg, scratch);
        break;
    case FUSE_FLUSH: {
        const struct fuse_flush_in *in = arg;
        reply_error(m, u, vault_file_flush(((Handle *)(uintptr_t)in->fh)->file));
        break;
    }
    case FUSE_FSYNC: {
        const struct fuse_fsync_in *in = arg;
        reply_error(m, u, vault_file_sync(((Handle *)(uintptr_t)in->fh)->file));
        break;
    }
    case FUSE_FSYNCDIR:
        reply_error(m, u, vault_sync(m->v));
        break;
    case FUSE_RELEASE:
        handle_free(m, (Handle *)(uintptr_t)
                           ((const struct fuse_release_in *)arg)->fh);
        reply_error(m, u, 0);
        break;
    case FUSE_RELEASEDIR: {
        DirHandle *d = (DirHandle *)(uintptr_t)
                           ((const struct fuse_release_in *)arg)->fh;
        g_clear_pointer(&d->entries, g_ptr_array_unref);
        g_mutex_clear(&d->lock);
        g_free(d);
        reply_error(m, u, 0);
        break;
    }
    case FUSE_STATFS:
        do_statfs(m, u);
        break;
    case FUSE_INIT:
        do_init(m, u, arg);
        break;
    case FUSE_FORGET:
        node_forget(m, h->nodeid, ((const struct fuse_forget_in *)arg)->nlookup);
        break;                      /* these two get no answer */
    case FUSE_BATCH_FORGET: {
        const struct fuse_batch_forget_in *in = arg;
        const struct fuse_forget_one *f = (const void *)(in + 1);
        for (uint32_t i = 0; i < in->count; i++)
            node_forget(m, f[i].nodeid, f[i].nlookup);
        break;
    }
    case FUSE_INTERRUPT:
        break;                      /* everything here finishes soon anyway */
    default:
        reply(m, u, -ENOSYS, NULL, 0);
    }
}

static gpointer serve(gpointer data)
{
    Mount *m = data;
    uint8_t *buf = g_malloc(BUFFER + 1), *scratch = g_malloc(BUFFER);
    struct pollfd p[2] = {{m->fd, POLLIN, 0}, {m->stop, POLLIN, 0}};
    for (;;) {
        if (poll(p, 2, -1) < 0 && errno != EINTR)
            break;
        if (p[1].revents)
            break;
        ssize_t n = read(m->fd, buf, BUFFER);
        if (n < 0 && (errno == EAGAIN || errno == EINTR || errno == ENOENT))
            continue;               /* another thread was faster */
        if (n < (ssize_t)sizeof(struct fuse_in_header)) {
            /* ENODEV: unmounted. */
            if (g_atomic_int_compare_and_exchange(&m->gone, 0, 1) &&
                !g_atomic_int_get(&m->stopping) && m->lost)
                m->lost(m, m->data);
            break;
        }
        buf[n] = 0;
        handle_request(m, (struct fuse_in_header *)buf,
                       buf + sizeof(struct fuse_in_header), scratch);
    }
    wipe(buf, BUFFER);
    wipe(scratch, BUFFER);
    g_free(buf);
    g_free(scratch);
    return NULL;
}

/* ======================================================================== */
/* Mounting                                                                  */
/* ======================================================================== */

static const char *helper(void)
{
    static const char *name;
    static gsize once;
    if (g_once_init_enter(&once)) {
        static const char *const candidates[] = {"fusermount3", "fusermount"};
        for (size_t i = 0; i < G_N_ELEMENTS(candidates) && !name; i++) {
            g_autofree char *p = g_find_program_in_path(candidates[i]);
            if (p)
                name = candidates[i];
        }
        g_once_init_leave(&once, 1);
    }
    return name;
}

const char *mount_unavailable(void)
{
    if (access("/dev/fuse", F_OK))
        return "The kernel's FUSE support is not available (/dev/fuse is "
               "missing).";
    if (!helper())
        return "The program fusermount3 is missing. Install the package "
               "\"fuse3\".";
    return NULL;
}

/* Somebody may have detached the folder while programs still have files open. */
/* The folder that a line of mountinfo is about, if it is one of FUSE, else NULL. The line has
 * id, parent, device, root, folder, options, others that may be missing, "-", type, source...
 * by: how the source has to begin. */
static char *fuse_folder(const char *line, const char *by)
{
    const char *type = strstr(line, " - fuse."), *source = type ? strchr(type + 3, ' ') : NULL;
    if (!source || !g_str_has_prefix(source + 1, by))
        return NULL;
    g_auto(GStrv) f = g_strsplit(line, " ", 6);
    return g_strv_length(f) > 5 ? g_strcompress(f[4]) : NULL;
}

static bool is_mounted(const char *folder)
{
    g_autofree char *all = NULL;
    if (!g_file_get_contents("/proc/self/mountinfo", &all, NULL, NULL))
        return true;
    g_auto(GStrv) lines = g_strsplit(all, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        g_autofree char *where = fuse_folder(lines[i], "");
        if (!g_strcmp0(where, folder))
            return true;
    }
    return false;
}

/* Whether the program behind it is gone. stat() would not do: for a moment, the kernel still
 * remembers what that program has said. */
static bool is_dead(const char *folder)
{
    struct statvfs st;
    return statvfs(folder, &st) && errno == ENOTCONN;
}

static bool unmount(const char *folder, bool lazy, GError **error)
{
    g_autofree char *err = NULL;
    g_autoptr(GSubprocess) p =
        lazy ? g_subprocess_new(G_SUBPROCESS_FLAGS_STDERR_PIPE, error, helper(),
                                "-u", "-z", "--", folder, NULL)
             : g_subprocess_new(G_SUBPROCESS_FLAGS_STDERR_PIPE, error, helper(),
                                "-u", "--", folder, NULL);
    if (!p || !g_subprocess_communicate_utf8(p, NULL, NULL, NULL, &err, error))
        return false;
    if (g_subprocess_get_successful(p))
        return true;
    bool busy = err && strstr(err, "busy");
    g_set_error(error, G_IO_ERROR, busy ? G_IO_ERROR_BUSY : G_IO_ERROR_FAILED,
                "%s", busy ? "The folder is in use." : g_strstrip(err));
    return false;
}

static int receive_fd(int sock)
{
    union {
        struct cmsghdr h;
        char buf[CMSG_SPACE(sizeof(int))];
    } c;
    char byte;
    struct iovec iov = {&byte, 1};
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = &c,
                         .msg_controllen = sizeof c};
    ssize_t n;
    int fd = -1;
    do
        n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&msg) : NULL;
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
        memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

static int open_fuse(const char *folder, const char *options, GError **error)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "%s",
                    g_strerror(errno));
        return -1;
    }
    g_autoptr(GSubprocessLauncher) l =
        g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDERR_PIPE);
    g_subprocess_launcher_take_fd(l, sv[1], 3);
    g_subprocess_launcher_setenv(l, "_FUSE_COMMFD", "3", TRUE);
    g_autoptr(GSubprocess) p = g_subprocess_launcher_spawn(
        l, error, helper(), "-o", options, "--", folder, NULL);
    g_subprocess_launcher_close(l);
    int fd = p ? receive_fd(sv[0]) : -1;
    close(sv[0]);
    if (p) {
        g_autofree char *err = NULL;
        g_subprocess_communicate_utf8(p, NULL, NULL, NULL, &err, NULL);
        if (fd < 0)
            g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "Mounting failed: %s",
                        err && *g_strstrip(err) ? err : "unknown reason");
    }
    return fd;
}

/* Detaches the folder should this process die: a dead mount would make every
 * program that looks at it stumble. The shell waits for its input to end. made: it is to be
 * removed as well, see remove_folder(). */
static GSubprocess *start_watcher(const char *folder, bool made)
{
    g_autofree char *script = g_strdup_printf(
        "read -r _; %s -u -z -- \"$1\"; [ \"$2\" ] && rmdir -- \"$1\" && "
        "case ${1%%/*} in */Vaults) rmdir -- \"${1%%/*}\";; esac", helper());
    return g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
                                G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                            NULL, "sh", "-c", script, "sh", folder, made ? "made" : "", NULL);
}

static bool prepare_folder(const char *folder, bool *made, GError **error)
{
    /* Left over from a crash? */
    if (is_dead(folder))
        unmount(folder, true, NULL);
    *made = !g_mkdir(folder, 0700);
    if (!*made && errno == ENOENT) {
        g_autofree char *parent = g_path_get_dirname(folder);
        *made = !g_mkdir_with_parents(parent, 0755) && !g_mkdir(folder, 0700);
    }
    int fd = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC), err = errno;
    bool empty = false;
    if (fd >= 0) {
        DIR *d = fdopendir(fd);
        empty = d != NULL;
        for (struct dirent *de; empty && (de = readdir(d));)
            empty = g_str_equal(de->d_name, ".") || g_str_equal(de->d_name, "..");
        if (d)
            closedir(d);
        else
            close(fd);
    }
    if (!empty)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                    fd < 0 ? "%s cannot be used: %s."
                           : "%s is not empty, so nothing can be mounted there.",
                    folder, g_strerror(err));
    return empty;
}

static void remove_folder(const char *folder)
{
    /* Also the parent, if that was the last vault in it. */
    if (!rmdir(folder)) {
        g_autofree char *parent = g_path_get_dirname(folder);
        if (g_str_has_suffix(parent, "/Vaults"))
            rmdir(parent);
    }
}

/* The watcher does this, unless it was killed as well. Another TuxFS that is still running
 * answers for its folders, so these are left alone. */
void mount_clean_up(const char *base)
{
    g_autofree char *all = NULL, *real = realpath(base, NULL);
    if (!g_file_get_contents("/proc/self/mountinfo", &all, NULL, NULL))
        return;
    g_auto(GStrv) lines = g_strsplit(all, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        g_autofree char *where = fuse_folder(lines[i], "TuxFS-");
        if (!where || !is_dead(where) || !unmount(where, true, NULL))
            continue;
        g_autofree char *parent = g_path_get_dirname(where);
        if (!g_strcmp0(parent, real))
            remove_folder(where);
    }
}

/* Every file that some program has open in a mounted vault is one here, too. */
static void allow_many_files(void)
{
    struct rlimit l;
    if (!getrlimit(RLIMIT_NOFILE, &l) && l.rlim_cur < 65536 &&
        l.rlim_cur < l.rlim_max) {
        l.rlim_cur = MIN(l.rlim_max, 65536);
        setrlimit(RLIMIT_NOFILE, &l);
    }
}

Mount *mount_new(Vault *v, const char *folder, const char *label,
                 MountLostFunc lost, gpointer data, GError **error)
{
    return mount_files(v, "/", NULL, folder, label, lost, data, error);
}

Mount *mount_files(Vault *v, const char *dir, char *const *names, const char *folder,
                   const char *label, MountLostFunc lost, gpointer data, GError **error)
{
    const char *missing = mount_unavailable();
    bool made = false;
    if (missing) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, missing);
        return NULL;
    }
    if (!prepare_folder(folder, &made, error))
        return NULL;
    allow_many_files();
    g_autofree char *real = realpath(folder, NULL);
    if (real)
        folder = real;

    /* Commas and backslashes mean something in mount options. The type is that of
     * the official programs, as KDE knows them: it stores no preview pictures of
     * what is in such folders. */
    g_autofree char *name = g_strdelimit(g_strdup(label), ",\\\n \t", '_');
    g_autofree char *options = g_strdup_printf(
        "%s,nosuid,nodev,noatime,default_permissions,fsname=%s,subtype=%s",
        vault_read_only(v) ? "ro" : "rw", name,
        vault_type(v) == VAULT_CRYFS ? "cryfs" : "gocryptfs");
    int fd = open_fuse(folder, options, error);
    if (fd < 0) {
        if (made)
            remove_folder(folder);
        return NULL;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);

    Mount *m = g_new0(Mount, 1);
    m->since = g_get_real_time() / G_USEC_PER_SEC;
    m->v = vault_ref(v);
    m->folder = g_strdup(folder);
    m->made_folder = made;
    m->fd = fd;
    m->stop = eventfd(0, EFD_CLOEXEC);
    m->uid = getuid();
    m->gid = getgid();
    m->lost = lost;
    m->data = data;
    m->top = g_strdup(g_str_equal(dir, "/") ? "" : dir);
    if (names) {
        m->only = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        m->users = g_hash_table_new_full(NULL, NULL, NULL, g_free);
    }
    for (; names && *names; names++)
        g_hash_table_add(m->only, g_strdup(*names));
    g_mutex_init(&m->nodes_lock);
    g_rw_lock_init(&m->names);
    m->by_id = g_hash_table_new(g_int64_hash, g_int64_equal);
    m->by_name = g_hash_table_new(name_hash, name_equal);
    m->by_ino = g_hash_table_new(ino_hash, ino_equal);
    Node *root = g_new0(Node, 1);
    root->id = FUSE_ROOT_ID;
    root->lookups = 1;
    g_hash_table_insert(m->by_id, &root->id, root);
    m->next_id = FUSE_ROOT_ID + 1;
    for (int i = 0; i < THREADS; i++)
        m->threads[i] = g_thread_new("mount", serve, m);
    m->watcher = start_watcher(folder, made);
    return m;
}

const char *mount_folder(const Mount *m)
{
    return m->folder;
}

char *mount_inner(const Mount *m, const char *path)
{
    if (!vault_path_within(path, m->folder))
        return NULL;
    const char *rest = path + strlen(m->folder);
    if (m->only) {                  /* the folder itself has more in it than one can see */
        g_auto(GStrv) parts = g_strsplit(*rest ? rest + 1 : "", "/", 2);
        if (!parts[0] || !can_see((Mount *)m, FUSE_ROOT_ID, parts[0]))
            return NULL;
    }
    return *rest ? g_strconcat(m->top, rest, NULL) : g_strdup(*m->top ? m->top : "/");
}

gint64 mount_since(const Mount *m)
{
    return m->since;
}

bool mount_is_gone(Mount *m)
{
    return g_atomic_int_get(&m->gone);
}

static void node_destroy(gpointer key, gpointer value, gpointer data)
{
    Node *n = value;
    (void)key;
    (void)data;
    /* Files that programs still have open after a forced unmount. */
    g_slist_free_full(n->handles, (GDestroyNotify)handle_unref);
    for (GSList *l = n->links; l; l = l->next) {
        g_free(((Link *)l->data)->name);
        g_free(l->data);
    }
    g_slist_free(n->links);
    g_free(n);
}

bool mount_free(Mount *m, bool force, GError **error)
{
    if (!m)
        return true;
    g_atomic_int_set(&m->stopping, 1);
    if (!g_atomic_int_get(&m->gone) && !unmount(m->folder, force, error)) {
        if (!g_atomic_int_get(&m->gone) && is_mounted(m->folder)) {
            g_atomic_int_set(&m->stopping, 0);
            return false;
        }
        g_clear_error(error);       /* somebody else has done it */
    }
    if (m->watcher) {
        g_subprocess_force_exit(m->watcher);
        g_subprocess_wait(m->watcher, NULL, NULL);
        g_object_unref(m->watcher);
    }
    uint64_t one = 1;
    if (write(m->stop, &one, sizeof one) != sizeof one)
        g_warning("eventfd: %s", g_strerror(errno));
    for (int i = 0; i < THREADS; i++)
        g_thread_join(m->threads[i]);
    close(m->fd);       /* aborts requests of programs that hang on */
    close(m->stop);
    if (m->made_folder)
        remove_folder(m->folder);
    g_hash_table_remove_all(m->by_name);
    g_hash_table_remove_all(m->by_ino);
    g_hash_table_foreach(m->by_id, node_destroy, NULL);
    g_hash_table_unref(m->by_name);
    g_hash_table_unref(m->by_ino);
    g_hash_table_unref(m->by_id);
    g_mutex_clear(&m->nodes_lock);
    g_rw_lock_clear(&m->names);
    vault_unref(m->v);
    g_clear_pointer(&m->only, g_hash_table_unref);
    g_clear_pointer(&m->users, g_hash_table_unref);
    g_free(m->top);
    g_free(m->folder);
    g_free(m);
    return true;
}

bool mount_in_way(const char *folder)
{
    /* What a crash has left behind is cleaned up when the folder is used, see
     * prepare_folder(). */
    return is_mounted(folder) && !is_dead(folder);
}

char **mount_users(Mount *m)
{
    g_autoptr(GHashTable) names =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GHashTableIter it;
    gpointer pid, start;
    g_mutex_lock(&m->nodes_lock);
    if (m->users)
        g_hash_table_iter_init(&it, m->users);
    while (m->users && g_hash_table_iter_next(&it, &pid, &start)) {
        char *name = NULL;
        if (process_start(GPOINTER_TO_INT(pid), &name) == *(const guint64 *)start)
            g_hash_table_add(names, name);
        else
            g_free(name);
    }
    g_mutex_unlock(&m->nodes_lock);
    size_t len = strlen(m->folder);
    DIR *proc = opendir("/proc");
    for (struct dirent *de; proc && (de = readdir(proc));) {
        if (!g_ascii_isdigit(de->d_name[0]) || atoi(de->d_name) == getpid())
            continue;
        g_autofree char *fds = g_strdup_printf("/proc/%s/fd", de->d_name);
        DIR *d = opendir(fds);
        bool uses = false;
        for (struct dirent *f; d && !uses && (f = readdir(d));) {
            /* ".." stands in for the working directory. */
            g_autofree char *link =
                g_str_equal(f->d_name, "..")
                    ? g_strdup_printf("/proc/%s/cwd", de->d_name)
                    : g_build_filename(fds, f->d_name, NULL);
            char target[PATH_MAX];
            ssize_t n = readlink(link, target, sizeof target - 1);
            uses = n >= (ssize_t)len && !strncmp(target, m->folder, len) &&
                   ((size_t)n == len || target[len] == '/');
        }
        if (d)
            closedir(d);
        if (uses) {
            g_autofree char *comm = g_strdup_printf("/proc/%s/comm", de->d_name);
            char *name = NULL;
            if (g_file_get_contents(comm, &name, NULL, NULL))
                g_hash_table_add(names, g_strchomp(name));
        }
    }
    if (proc)
        closedir(proc);
    guint n;
    char **out = (char **)g_hash_table_get_keys_as_array(names, &n);
    g_hash_table_steal_all(names);
    return out;
}
