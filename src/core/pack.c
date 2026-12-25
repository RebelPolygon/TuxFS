/* TuxFS - a whole vault in one file.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "pack.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

#define RECORD      512
#define COPY        (1 << 20)
#define MAX_EXTRA   (1 << 20)       /* of names and attributes of one entry */

typedef struct {
    char name[100], mode[8], uid[8], gid[8], size[12], mtime[12], sum[8], type;
    char link[100], magic[8], uname[32], gname[32], major[8], minor[8], prefix[155];
    char pad[12];
} Header;
G_STATIC_ASSERT(sizeof(Header) == RECORD);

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

/* Where that fails, the mode is not worth stopping for. */
static void set_mode(int at, const char *name, mode_t mode)
{
    if (fchmodat(at, name, mode, 0))
        g_debug("%s: %s", name, g_strerror(errno));
}

/* Modes in a vault come from its files, and may forbid what has to be done here. If
 * so, the mode is changed, and changed set; mode is the one it had. */
static int open_despite_mode(int at, const char *name, int flags, bool *changed,
                             mode_t *mode)
{
    struct stat st;
    int fd = openat(at, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | flags);
    *changed = false;
    if (fd >= 0 || errno != EACCES || fstatat(at, name, &st, AT_SYMLINK_NOFOLLOW) ||
        !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)))
        return fd;
    *mode = st.st_mode & 07777;
    *changed = !fchmodat(at, name, *mode | 0700, 0);
    if (!*changed) {
        errno = EACCES;
        return -1;
    }
    return openat(at, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | flags);
}

static void remove_tree(int at, const char *name)
{
    bool changed;
    mode_t mode;
    int fd = open_despite_mode(at, name, O_DIRECTORY, &changed, &mode);
    DIR *d = fd < 0 ? NULL : fdopendir(fd);
    if (d && fchmod(fd, 0700))
        g_debug("%s: %s", name, g_strerror(errno));
    for (struct dirent *de; d && (de = readdir(d));) {
        if (g_str_equal(de->d_name, ".") || g_str_equal(de->d_name, ".."))
            continue;
        if (unlinkat(fd, de->d_name, 0) && (errno == EISDIR || errno == EPERM))
            remove_tree(fd, de->d_name);
    }
    if (d)
        closedir(d);
    unlinkat(at, name, AT_REMOVEDIR);
}

void pack_remove_tree(const char *path)
{
    remove_tree(AT_FDCWD, path);
}

static PackStamp stamp_of(const struct stat *st)
{
    return (PackStamp){st->st_size, st->st_mtim.tv_sec, st->st_mtim.tv_nsec};
}

static bool same_stamp(const PackStamp *a, const PackStamp *b)
{
    return a->size == b->size && a->sec == b->sec && a->nsec == b->nsec;
}

bool pack_stamp(const char *file, PackStamp *stamp)
{
    struct stat st;
    if (stat(file, &st))
        return false;
    *stamp = stamp_of(&st);
    return true;
}

/* ======================================================================== */
/* Writing                                                                   */
/* ======================================================================== */

typedef struct {
    int         fd;
    guint64     at;
    guint8     *buf;                /* COPY bytes */
    gsize       used;
    int         error;
    const char *top;                /* name of the folder inside */
    bool        exact_times;        /* down to the nanosecond */
    GHashTable *links;              /* "dev:ino" -> path, of files with several names */
    const Progress *progress;
    bool        stop;
} Out;

static void flush(Out *o)
{
    for (gsize done = 0; !o->error && done < o->used;) {
        ssize_t r = write(o->fd, o->buf + done, o->used - done);
        if (r < 0 && errno != EINTR)
            o->error = errno;
        else if (r > 0)
            done += (gsize)r;
    }
    o->at += o->used;
    o->used = 0;
}

static void out(Out *o, const void *data, gsize n)
{
    const guint8 *p = data;
    while (n && !o->error) {
        gsize k = MIN(n, COPY - o->used);
        if (p) {
            memcpy(o->buf + o->used, p, k);
            p += k;
        } else {
            memset(o->buf + o->used, 0, k);
        }
        o->used += k;
        n -= k;
        if (o->used == COPY)
            flush(o);
    }
}

static void pad_to(Out *o, guint size)
{
    guint64 now = o->at + o->used;
    out(o, NULL, (gsize)((size - now % size) % size));
}

static void header(Out *o, char type, const char *name, const char *link, guint mode,
                   guint64 size, gint64 mtime)
{
    Header h;
    memset(&h, 0, sizeof h);
    memcpy(h.name, name, MIN(strlen(name), sizeof h.name));     /* need not end */
    if (link)
        memcpy(h.link, link, MIN(strlen(link), sizeof h.link));
    g_snprintf(h.mode, sizeof h.mode, "%07o", mode & 07777);
    /* No owner: that would tell the user's name to whoever gets the file. */
    memcpy(h.uid, "0000000", 8);
    memcpy(h.gid, "0000000", 8);
    g_snprintf(h.size, sizeof h.size, "%011" G_GINT64_MODIFIER "o",
               size > 077777777777ull ? 0 : size);
    g_snprintf(h.mtime, sizeof h.mtime, "%011" G_GINT64_MODIFIER "o",
               (guint64)CLAMP(mtime, 0, 077777777777ll));
    h.type = type;
    memcpy(h.magic, "ustar\0" "00", 8);
    memset(h.sum, ' ', sizeof h.sum);
    guint sum = 0;
    for (gsize i = 0; i < sizeof h; i++)
        sum += ((guint8 *)&h)[i];
    g_snprintf(h.sum, sizeof h.sum, "%06o", sum);
    out(o, &h, sizeof h);
}

/* "LENGTH key=value\n", where LENGTH counts itself. */
static void extra(GByteArray *a, const char *key, const void *value, gsize n)
{
    gsize rest = strlen(key) + n + 3, len = rest + 1;
    char num[24];
    while (rest + (gsize)g_snprintf(num, sizeof num, "%zu", len) != len)
        len = rest + strlen(num);
    g_byte_array_append(a, (const guint8 *)num, (guint)strlen(num));
    g_byte_array_append(a, (const guint8 *)" ", 1);
    g_byte_array_append(a, (const guint8 *)key, (guint)strlen(key));
    g_byte_array_append(a, (const guint8 *)"=", 1);
    g_byte_array_append(a, value, (guint)n);
    g_byte_array_append(a, (const guint8 *)"\n", 1);
}

static void extra_text(GByteArray *a, const char *key, const char *value)
{
    extra(a, key, value, strlen(value));
}

/* gocryptfs keeps (encrypted) attributes of files as attributes. */
static void add_attributes(GByteArray *a, int fd)
{
    ssize_t n = flistxattr(fd, NULL, 0);
    g_autofree char *names = n > 0 ? g_malloc((gsize)n) : NULL;
    n = names ? flistxattr(fd, names, (size_t)n) : 0;
    for (const char *p = names; names && p < names + n; p += strlen(p) + 1) {
        if (!g_str_has_prefix(p, "user."))
            continue;
        ssize_t len = fgetxattr(fd, p, NULL, 0);
        g_autofree char *value = len >= 0 ? g_malloc((gsize)len + 1) : NULL;
        if (!value || fgetxattr(fd, p, value, (size_t)len) != len)
            continue;
        g_autofree char *key = g_strconcat("SCHILY.xattr.", p, NULL);
        extra(a, key, value, (gsize)len);
    }
}

static void entry(Out *o, char type, const char *path, const char *link,
                  const struct stat *st, int fd)
{
    g_autoptr(GByteArray) a = g_byte_array_new();
    g_autofree char *name = type == '5' ? g_strconcat(path, "/", NULL) : g_strdup(path);
    guint64 size = type == '0' ? (guint64)st->st_size : 0;
    if (strlen(name) > 100)
        extra_text(a, "path", name);
    if (link && strlen(link) > 100)
        extra_text(a, "linkpath", link);
    if (size > 077777777777ull) {
        g_autofree char *s = g_strdup_printf("%" G_GUINT64_FORMAT, size);
        extra_text(a, "size", s);
    }
    if ((o->exact_times && st->st_mtim.tv_nsec) || st->st_mtim.tv_sec < 0) {
        g_autofree char *s = g_strdup_printf("%" G_GINT64_FORMAT ".%09ld",
                                             (gint64)st->st_mtim.tv_sec,
                                             st->st_mtim.tv_nsec);
        extra_text(a, "mtime", s);
    }
    if (fd >= 0)
        add_attributes(a, fd);
    if (a->len) {
        header(o, 'x', "TuxFS/attributes", NULL, 0644, a->len, st->st_mtim.tv_sec);
        out(o, a->data, a->len);
        pad_to(o, RECORD);
    }
    header(o, type, name, link, st->st_mode, size, st->st_mtim.tv_sec);
}

/* path: as in the archive; name: in the folder dir. */
static bool pack_file(Out *o, int dir, const char *name, const char *path,
                      const struct stat *seen, GError **error)
{
    struct stat st = *seen;
    if (S_ISLNK(st.st_mode)) {
        g_autofree char *to = g_malloc0((gsize)st.st_size + 1);
        if (readlinkat(dir, name, to, (size_t)st.st_size) != st.st_size)
            return fail(error, EIO, name);
        entry(o, '2', path, to, &st, -1);
        return true;
    }
    if (st.st_nlink > 1) {
        char *id = g_strdup_printf("%" G_GUINT64_FORMAT ":%" G_GUINT64_FORMAT,
                                   (guint64)st.st_dev, (guint64)st.st_ino);
        const char *before = g_hash_table_lookup(o->links, id);
        if (before) {
            entry(o, '1', path, before, &st, -1);
            g_free(id);
            return true;
        }
        g_hash_table_insert(o->links, id, g_strdup(path));
    }
    bool changed;
    mode_t mode;
    int fd = open_despite_mode(dir, name, 0, &changed, &mode);
    if (changed)
        set_mode(dir, name, mode);
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        fail(error, fd < 0 ? errno : EIO, "A file of the vault cannot be read");
        if (fd >= 0)
            close(fd);
        return false;
    }
    entry(o, '0', path, NULL, &st, fd);
    bool ok = true;
    for (guint64 left = (guint64)st.st_size; ok && left;) {
        if (o->used == COPY)
            flush(o);
        gsize want = (gsize)MIN(left, COPY - o->used);
        ssize_t r = read(fd, o->buf + o->used, want);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            ok = fail(error, r ? errno : EIO, "A file of the vault cannot be read");
        } else {
            o->used += (gsize)r;
            left -= (guint64)r;
            if (o->progress && !o->progress->advance(o->progress->data, (guint64)r))
                ok = stopped(error);
        }
    }
    close(fd);
    pad_to(o, RECORD);
    return ok;
}

static int by_name(gconstpointer a, gconstpointer b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool is_config(const char *name)
{
    return g_str_equal(name, "gocryptfs.conf") || g_str_equal(name, "cryfs.config");
}

static bool pack_folder(Out *o, int at, const char *name, const char *path,
                        GError **error)
{
    struct stat st;
    bool changed;
    mode_t mode;
    int fd = open_despite_mode(at, name, O_DIRECTORY, &changed, &mode);
    int copy = fd < 0 ? -1 : dup(fd);
    DIR *d = copy < 0 ? NULL : fdopendir(copy);
    if (!d || fstat(fd, &st)) {
        fail(error, errno, "A folder of the vault cannot be read");
        if (d)
            closedir(d);
        else if (copy >= 0)
            close(copy);
        if (fd >= 0)
            close(fd);
        if (changed)
            set_mode(at, name, mode);
        return false;
    }
    if (changed)
        st.st_mode = (st.st_mode & ~(mode_t)07777) | mode;
    entry(o, '5', path, NULL, &st, fd);
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    errno = 0;
    for (struct dirent *de; (de = readdir(d));)
        if (!g_str_equal(de->d_name, ".") && !g_str_equal(de->d_name, ".."))
            g_ptr_array_add(names, g_strdup(de->d_name));
    bool ok = !errno || fail(error, errno, "A folder of the vault cannot be read");
    closedir(d);
    g_ptr_array_sort(names, by_name);
    /* The config comes first, so that a password can be checked at once. */
    for (int pass = 0; pass < 2; pass++)
        for (guint i = 0; ok && !o->error && i < names->len; i++) {
            const char *n = names->pdata[i];
            if (is_config(n) == (pass == 1))
                continue;
            g_autofree char *p = g_strconcat(path, "/", n, NULL);
            /* Going on without a file that is gone would be a loss nobody notices. */
            if (fstatat(fd, n, &st, AT_SYMLINK_NOFOLLOW))
                ok = fail(error, errno, "The vault changed while it was read");
            else if (S_ISDIR(st.st_mode))
                ok = pack_folder(o, fd, n, p, error);
            else if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))
                ok = pack_file(o, fd, n, p, &st, error);
        }
    close(fd);
    if (changed)
        set_mode(at, name, mode);
    return ok;
}

static guint64 folder_size(int at, const char *name)
{
    guint64 sum = 0;
    int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    DIR *d = fd < 0 ? NULL : fdopendir(fd);
    for (struct dirent *de; d && (de = readdir(d));) {
        struct stat st;
        if (g_str_equal(de->d_name, ".") || g_str_equal(de->d_name, "..") ||
            fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW))
            continue;
        sum += S_ISDIR(st.st_mode) ? folder_size(fd, de->d_name)
               : S_ISREG(st.st_mode) ? (guint64)st.st_size : 0;
    }
    if (d)
        closedir(d);
    return sum;
}

/* While it is written, the file has a name like ".Personal.tuxvault.a1B2c3.part".
 * Whoever writes to it holds a lock, so others without one are from a crash. */
static char *part_name(const char *file)
{
    g_autofree char *dir = g_path_get_dirname(file), *base = g_path_get_basename(file);
    return g_strdup_printf("%s/.%.200s.XXXXXX.part", dir, base);
}

static void remove_old_parts(const char *file)
{
    g_autofree char *dir = g_path_get_dirname(file), *like = part_name(file);
    const char *base = like + strlen(dir) + 1;
    const gsize len = strlen(base), fixed = len - strlen("XXXXXX.part");
    GDir *d = g_dir_open(dir, 0, NULL);
    for (const char *n; d && (n = g_dir_read_name(d));) {
        if (strlen(n) != len || strncmp(n, base, fixed) || !g_str_has_suffix(n, ".part"))
            continue;
        g_autofree char *path = g_build_filename(dir, n, NULL);
        int fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB))
            unlink(path);
        if (fd >= 0)
            close(fd);
    }
    if (d)
        g_dir_close(d);
}

/* "Personal.tuxvault" -> "Personal (changes from this computer).tuxvault" */
static char *beside(const char *file)
{
    g_autofree char *stem =
        g_str_has_suffix(file, PACK_SUFFIX)
            ? g_strndup(file, strlen(file) - strlen(PACK_SUFFIX)) : g_strdup(file);
    for (int n = 1;; n++) {
        char *p = n == 1 ? g_strdup_printf("%s (changes from this computer)%s", stem,
                                           PACK_SUFFIX)
                         : g_strdup_printf("%s (changes from this computer %d)%s",
                                           stem, n, PACK_SUFFIX);
        if (!g_file_test(p, G_FILE_TEST_EXISTS) || n > 999)
            return p;
        g_free(p);
    }
}

/* So that a new name survives a power cut. Not all file systems can do that. */
static int sync_folder_of(const char *file)
{
    g_autofree char *dir = g_path_get_dirname(file);
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int e = fd >= 0 && fsync(fd) && (errno == EIO || errno == ENOSPC) ? errno : 0;
    if (fd >= 0)
        close(fd);
    return e;
}

bool pack_create(const char *dir, const char *path, const char *name,
                 int repair_percent, const PackStamp *expected, char **stored,
                 const Progress *progress, GError **error)
{
    g_autofree char *real = realpath(path, NULL);
    const char *file = real ? real : path;
    g_autofree char *temp = part_name(file);
    g_autofree char *top = g_strdelimit(g_strdup(name), "/", '-');
    struct stat old;
    mode_t mode = stat(file, &old) ? 0644 : old.st_mode & 0777;
    if (!*top || g_str_equal(top, ".") || g_str_equal(top, "..")) {
        g_free(top);
        top = g_strdup("Vault");
    }
    if (vault_detect(dir) == VAULT_UNKNOWN) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            "This folder is not a vault.");
        return false;
    }
    remove_old_parts(file);
    int fd = mkostemps(temp, 5, O_CLOEXEC);
    if (fd < 0)
        return fail(error, errno, "The file cannot be written");
    flock(fd, LOCK_EX | LOCK_NB);
    Out o = {.fd = fd, .buf = g_malloc(COPY), .progress = progress};
    o.exact_times = vault_detect(dir) == VAULT_GOCRYPTFS;
    o.links = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    if (progress)
        progress->total(progress->data, folder_size(AT_FDCWD, dir));
    bool ok = pack_folder(&o, AT_FDCWD, dir, top, error);
    if (ok) {
        out(&o, NULL, 2 * RECORD);
        pad_to(&o, 10240);          /* as tar does */
        flush(&o);
    }
    if (ok && o.error)
        ok = fail(error, o.error, "The file cannot be written");
    if (ok && repair_percent > 0)
        ok = repair_append(fd, repair_percent, progress, error);
    if (ok && (fchmod(fd, mode) || fsync(fd)))
        ok = fail(error, errno, "The file cannot be written");
    /* As late as possible: somebody else may have written to it while we did. */
    PackStamp now;
    g_autofree char *to = ok && expected && pack_stamp(file, &now) &&
                                  !same_stamp(&now, expected)
                              ? beside(file) : g_strdup(file);
    if (ok && rename(temp, to))
        ok = fail(error, errno, "The file cannot be replaced");
    else if (!ok)
        unlink(temp);
    int e = ok ? sync_folder_of(to) : 0;
    if (e)
        ok = fail(error, e, "The file cannot be written");
    if (ok && stored)
        *stored = g_steal_pointer(&to);
    close(fd);
    g_free(o.buf);
    g_hash_table_unref(o.links);
    return ok;
}

/* ======================================================================== */
/* Reading                                                                   */
/* ======================================================================== */

typedef struct {
    int         fd;
    guint64     at, end;            /* end of the archive; repair data follows */
    guint8     *buf;                /* COPY bytes */
    guint       skipped;            /* damaged places */
    bool        complete;           /* has come to the mark for the end */
    const Progress *progress;
    /* The entry read last */
    char        type;
    char       *path, *link;        /* path without the folder at the top */
    guint       mode;
    guint64     size, data;         /* data: where its contents are */
    struct timespec mtime;
    GPtrArray  *attributes;         /* names and values (GBytes) in turn */
} Archive;

static void entry_clear(Archive *a)
{
    g_clear_pointer(&a->path, g_free);
    g_clear_pointer(&a->link, g_free);
    g_ptr_array_set_size(a->attributes, 0);
}

static bool read_exactly(int fd, void *buf, gsize n, guint64 at)
{
    for (gsize done = 0; done < n;) {
        ssize_t r = pread(fd, (char *)buf + done, n - done, (off_t)(at + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        done += (gsize)r;
    }
    return true;
}

/* Octal, or binary if the first bit is set (as GNU tar does for large files). */
static guint64 number(const char *p, gsize n)
{
    guint64 v = 0;
    if ((guint8)*p & 0x80) {
        for (gsize i = 1; i < n; i++)
            v = v << 8 | (guint8)p[i];
        return v;
    }
    for (gsize i = 0; i < n && p[i]; i++)
        if (p[i] >= '0' && p[i] <= '7')
            v = v << 3 | (guint64)(p[i] - '0');
    return v;
}

static bool header_good(const Header *h)
{
    guint sum = 0;
    for (gsize i = 0; i < sizeof *h; i++)
        sum += i >= G_STRUCT_OFFSET(Header, sum) && i < G_STRUCT_OFFSET(Header, type)
                   ? ' ' : ((const guint8 *)h)[i];
    return !memcmp(h->magic, "ustar", 5) && number(h->sum, sizeof h->sum) == sum;
}

static bool all_zero(const void *p, gsize n)
{
    for (gsize i = 0; i < n; i++)
        if (((const guint8 *)p)[i])
            return false;
    return true;
}

static void read_extras(Archive *a, const char *p, gsize n, char **path, char **link)
{
    const char *end = p + n;
    while (p < end) {
        char *space;
        guint64 len = g_ascii_strtoull(p, &space, 10);
        if (len < 5 || len > (guint64)(end - p) || *space != ' ')
            return;
        const char *key = space + 1, *last = p + len - 1;
        const char *eq = key < last ? memchr(key, '=', (gsize)(last - key)) : NULL;
        if (!eq)
            return;
        g_autofree char *k = g_strndup(key, (gsize)(eq - key));
        g_autofree char *v = g_strndup(eq + 1, (gsize)(last - eq - 1));
        if (g_str_equal(k, "path")) {
            g_free(*path);
            *path = g_steal_pointer(&v);
        } else if (g_str_equal(k, "linkpath")) {
            g_free(*link);
            *link = g_steal_pointer(&v);
        } else if (g_str_equal(k, "size")) {
            a->size = g_ascii_strtoull(v, NULL, 10);
        } else if (g_str_equal(k, "mtime")) {
            const char *dot = strchr(v, '.');
            a->mtime.tv_sec = (time_t)g_ascii_strtoll(v, NULL, 10);
            a->mtime.tv_nsec = 0;
            for (long unit = 100000000; dot && g_ascii_isdigit(*++dot); unit /= 10)
                a->mtime.tv_nsec += (*dot - '0') * unit;
        } else if (g_str_has_prefix(k, "SCHILY.xattr.user.")) {
            g_ptr_array_add(a->attributes, g_bytes_new(k + 13, strlen(k + 13) + 1));
            g_ptr_array_add(a->attributes,
                            g_bytes_new(eq + 1, (gsize)(last - eq - 1)));
        }
        p += len;
    }
}

/* Without the folder at the top, and only if it stays below the target. NULL: not
 * usable; "": the folder itself. */
static char *inner_path(const char *path)
{
    while (g_str_has_prefix(path, "./"))
        path += 2;
    const char *slash = strchr(path, '/');
    if (*path == '/' || !*path)
        return NULL;
    g_autofree char *rest = g_strdup(slash ? slash + 1 : "");
    gsize n = strlen(rest);
    while (n && rest[n - 1] == '/')
        rest[--n] = 0;
    g_auto(GStrv) names = g_strsplit(rest, "/", -1);
    for (int i = 0; names[i]; i++)
        if (!*names[i] || g_str_equal(names[i], ".") || g_str_equal(names[i], ".."))
            return NULL;
    return g_steal_pointer(&rest);
}

/* false: the end, or an error. */
static bool next_entry(Archive *a)
{
    g_autofree char *path = NULL, *link = NULL;
    bool extras = false, lost = false;
    entry_clear(a);
    while (a->at + RECORD <= a->end) {
        Header h;
        if (!read_exactly(a->fd, &h, RECORD, a->at))
            return false;
        if (!header_good(&h)) {
            if (all_zero(&h, sizeof h) && !lost) {
                a->complete = true;
                return false;
            }
            /* Damaged: go on with the next one that makes sense. */
            a->skipped += !lost;
            lost = true;
            extras = false;
            a->at += RECORD;
            continue;
        }
        lost = false;
        guint64 size = number(h.size, sizeof h.size);
        a->data = a->at + RECORD;
        if (h.type == 'x' || h.type == 'g' || h.type == 'L' || h.type == 'K') {
            g_autofree char *buf = size <= MAX_EXTRA ? g_malloc0(size + 1) : NULL;
            if (!buf || !read_exactly(a->fd, buf, size, a->data))
                return false;
            if (h.type == 'x') {
                if (!extras) {
                    a->size = G_MAXUINT64;
                    a->mtime.tv_nsec = -1;
                }
                extras = true;
                read_extras(a, buf, size, &path, &link);
            } else if (h.type == 'L') {             /* GNU tar's way */
                g_free(path);
                path = g_strdup(buf);
            } else if (h.type == 'K') {
                g_free(link);
                link = g_strdup(buf);
            }
            a->at = a->data + (size + RECORD - 1) / RECORD * RECORD;
            continue;
        }
        if (!path) {
            g_autofree char *name = g_strndup(h.name, sizeof h.name);
            g_autofree char *prefix = g_strndup(h.prefix, sizeof h.prefix);
            path = *prefix && !memcmp(h.magic, "ustar\0", 6)
                       ? g_strconcat(prefix, "/", name, NULL) : g_strdup(name);
        }
        if (!link)
            link = g_strndup(h.link, sizeof h.link);
        a->type = h.type ? h.type : '0';
        a->mode = (guint)number(h.mode, sizeof h.mode) & 0777;
        if (!extras || a->size == G_MAXUINT64)
            a->size = a->type == '0' ? size : 0;
        if (!extras || a->mtime.tv_nsec < 0)
            a->mtime = (struct timespec){(time_t)number(h.mtime, sizeof h.mtime), 0};
        a->path = inner_path(path);
        a->link = a->type == '1' ? inner_path(link) : g_steal_pointer(&link);
        if (a->size > a->end - a->data)
            return false;
        a->at = a->data + (a->size + RECORD - 1) / RECORD * RECORD;
        return true;
    }
    return false;
}

static bool archive_open(Archive *a, const char *file, GError **error)
{
    *a = (Archive){.fd = open(file, O_RDONLY | O_CLOEXEC)};
    if (a->fd < 0)
        return fail(error, errno, "The file cannot be opened");
    a->end = repair_payload(a->fd);
    a->attributes = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    a->buf = g_malloc(COPY);
    return true;
}

static void archive_close(Archive *a)
{
    entry_clear(a);
    g_ptr_array_unref(a->attributes);
    g_free(a->buf);
    close(a->fd);
}

static VaultType type_of(const char *path)
{
    return !path ? VAULT_UNKNOWN
           : g_str_equal(path, "gocryptfs.conf") ? VAULT_GOCRYPTFS
           : g_str_equal(path, "cryfs.config")   ? VAULT_CRYFS : VAULT_UNKNOWN;
}

/* Somebody may have packed the folder with tar, so the config can be anywhere. */
static bool find_config(Archive *a)
{
    while (next_entry(a))
        if (a->type == '0' && type_of(a->path) != VAULT_UNKNOWN)
            return true;
    return false;
}

VaultType pack_detect(const char *file)
{
    Archive a;
    struct stat st;
    if (stat(file, &st) || !S_ISREG(st.st_mode) || !archive_open(&a, file, NULL))
        return VAULT_UNKNOWN;
    VaultType t = find_config(&a) ? type_of(a.path) : VAULT_UNKNOWN;
    archive_close(&a);
    return t;
}

/* Goes down one folder after the other, so that no link can lead elsewhere. */
static int open_parent(int root, const char *path, const char **name)
{
    int fd = dup(root);
    for (const char *s; fd >= 0 && (s = strchr(path, '/')); path = s + 1) {
        g_autofree char *part = g_strndup(path, (gsize)(s - path));
        int next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (next < 0 && errno == ENOENT && !mkdirat(fd, part, 0755))
            next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        close(fd);
        fd = next;
    }
    *name = path;
    return fd;
}

static int unpack_contents(Archive *a, int fd, bool *stop)
{
    for (guint64 done = 0; done < a->size;) {
        gsize n = (gsize)MIN(COPY, a->size - done);
        ssize_t r = pread(a->fd, a->buf, n, (off_t)(a->data + done));
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return r ? errno : EIO;
        for (ssize_t w = 0; w < r;) {
            ssize_t k = write(fd, a->buf + w, (size_t)(r - w));
            if (k < 0 && errno != EINTR)
                return errno;
            w += MAX(k, 0);
        }
        done += (guint64)r;
        if (a->progress && !a->progress->advance(a->progress->data, (guint64)r)) {
            *stop = true;
            return ECANCELED;
        }
    }
    return 0;
}

static int unpack_entry(Archive *a, int root, bool *stop)
{
    const char *name;
    int dir = open_parent(root, a->path, &name), r = 0, fd = -1;
    struct timespec ts[2] = {{0, UTIME_OMIT}, a->mtime};
    if (dir < 0)
        return errno;
    switch (a->type) {
    case '5':
        if (*name && mkdirat(dir, name, 0700) && errno != EEXIST)
            r = errno;
        fd = r || !*name ? -1 : openat(dir, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                                                      O_NOFOLLOW);
        break;
    case '2':
        if (symlinkat(a->link, dir, name))
            r = errno;
        else
            utimensat(dir, name, ts, AT_SYMLINK_NOFOLLOW);
        break;
    case '1': {
        const char *from;
        int src = a->link ? open_parent(root, a->link, &from) : -1;
        if (src < 0 || linkat(src, from, dir, name, 0))
            r = errno;
        if (src >= 0)
            close(src);
        break;
    }
    case '0':
        fd = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        r = fd < 0 ? errno : unpack_contents(a, fd, stop);
        break;
    default:
        break;                      /* devices and the like: not in a vault */
    }
    if (fd >= 0) {
        for (guint i = 0; i + 1 < a->attributes->len; i += 2) {
            gsize n;
            const char *key = g_bytes_get_data(a->attributes->pdata[i], NULL);
            const void *value = g_bytes_get_data(a->attributes->pdata[i + 1], &n);
            fsetxattr(fd, key, value ? value : "", n, 0);
        }
        /* Folders stay writable: more is to come, and we have to change them. */
        if (!r && (fchmod(fd, a->type == '5' ? a->mode | 0700 : a->mode) ||
                   (a->type == '0' && futimens(fd, ts))))
            r = errno;
        if (close(fd) && !r)
            r = errno;
    }
    close(dir);
    return r;
}

/* Whether a file system has room for so much more. */
static bool enough_room(const char *dir, guint64 need, GError **error)
{
    struct statvfs s;
    g_autofree char *parent = g_path_get_dirname(dir);
    if (statvfs(parent, &s) || (guint64)s.f_bavail * s.f_frsize > need + (64 << 20))
        return true;
    g_autofree char *size = g_format_size(need);
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
                "Opening this file takes %s of free space in %s.", size, parent);
    return false;
}

/* Whether an archive is complete and has nothing but zeros after its end. That is
 * what it looks like without repair data. If the end of the file was lost, as after
 * a copy that was interrupted, it looks different, and is worth a closer look. */
bool pack_ends_well(const char *file)
{
    Archive a;
    if (!archive_open(&a, file, NULL))
        return true;
    while (next_entry(&a))
        ;
    bool plain = !a.skipped && a.complete && a.end - a.at <= COPY &&
                 read_exactly(a.fd, a.buf, a.end - a.at, a.at) &&
                 all_zero(a.buf, a.end - a.at);
    archive_close(&a);
    return plain;
}

static bool check_and_repair(const char *file, const Progress *progress,
                             RepairReport **found, GError **error)
{
    int fd = open(file, O_RDWR | O_CLOEXEC);
    bool writable = fd >= 0;
    if (!writable)
        fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fail(error, errno, "The file cannot be opened");
    GError *e = NULL;
    RepairReport *r = repair_run_file(fd, writable ? REPAIR_FIX : REPAIR_LOOK,
                                      progress, &e);
    if (r && r->fixed)
        fsync(fd);
    if (r && writable)
        repair_renew(fd, r, progress);
    close(fd);
    if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_propagate_error(error, e);
        return false;
    }
    g_clear_error(&e);
    if (found && r && (r->damaged || r->bad_volumes))
        *found = g_steal_pointer(&r);
    repair_report_free(r);
    return true;
}

void pack_found_clear(PackFound *f)
{
    repair_report_free(f->repair);
    *f = (PackFound){0};
}

bool pack_extract(const char *file, const char *dir, const Progress *progress,
                  PackFound *found, GError **error)
{
    Archive a;
    struct stat before, after;
    *found = (PackFound){0};
    if ((pack_repair_percent(file) > 0 || !pack_ends_well(file)) &&
        !check_and_repair(file, progress, &found->repair, error))
        return false;
    if (!archive_open(&a, file, error))
        return false;
    if (fstat(a.fd, &before)) {
        fail(error, errno, "The file cannot be read");
        archive_close(&a);
        return false;
    }
    found->stamp = stamp_of(&before);
    a.progress = progress;
    g_autofree char *temp = g_strconcat(dir, ".part", NULL);
    remove_tree(AT_FDCWD, temp);
    bool ok = enough_room(dir, a.end, error), stop = false;
    if (ok && mkdir(temp, 0700))
        ok = fail(error, errno, "The vault cannot be unpacked");
    int root = ok ? open(temp, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    if (progress)
        progress->total(progress->data, a.end);
    guint files = 0;
    typedef struct {
        guint           mode;
        struct timespec time;
    } Folder;
    g_autoptr(GPtrArray) folders = g_ptr_array_new_with_free_func(g_free);
    g_autoptr(GArray) details = g_array_new(FALSE, FALSE, sizeof(Folder));
    guint top_mode = 0700;
    struct timespec top[2] = {{0, UTIME_OMIT}, {0, UTIME_OMIT}};
    while (ok && next_entry(&a)) {
        if (a.type == '5' && a.path && !*a.path) {
            top_mode = a.mode | 0700;
            top[1] = a.mtime;
        }
        int r = a.path && *a.path ? unpack_entry(&a, root, &stop) : 0;
        files += a.type == '0' && !r;
        if (a.type == '5' && a.path && *a.path && !r) {
            Folder f = {a.mode, a.mtime};
            g_ptr_array_add(folders, g_strdup(a.path));
            g_array_append_val(details, f);
        }
        if (stop)
            ok = stopped(error);
        else if (r && r != EEXIST)
            ok = fail(error, r, "The vault cannot be unpacked");
    }
    found->damaged = a.skipped || !a.complete;
    if (ok && (fstat(a.fd, &after) || before.st_size != after.st_size ||
               before.st_mtim.tv_sec != after.st_mtim.tv_sec ||
               before.st_mtim.tv_nsec != after.st_mtim.tv_nsec)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_BUSY,
                            "The file was changed while it was being read. Try again "
                            "when nothing else writes to it.");
        ok = false;
    }
    /* Only now, as putting something into a folder changes its time, and as its mode
     * may forbid that. The inner ones first. */
    for (guint i = folders->len; ok && i-- > 0;) {
        const char *name;
        const Folder *f = &g_array_index(details, Folder, i);
        struct timespec ts[2] = {{0, UTIME_OMIT}, f->time};
        int dir_fd = open_parent(root, folders->pdata[i], &name);
        if (dir_fd >= 0) {
            if ((f->mode & 0700) != 0700)
                set_mode(dir_fd, name, f->mode);
            utimensat(dir_fd, name, ts, AT_SYMLINK_NOFOLLOW);
            close(dir_fd);
        }
    }
    if (root >= 0) {
        if (ok && (fchmod(root, top_mode) || futimens(root, top)))
            ok = fail(error, errno, "The vault cannot be unpacked");
        close(root);
    }
    archive_close(&a);
    if (ok && vault_detect(temp) == VAULT_UNKNOWN) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            files ? "This file does not contain a vault."
                                  : "This is not a vault file.");
        ok = false;
    }
    if (ok && rename(temp, dir))
        ok = fail(error, errno, "The vault cannot be unpacked");
    if (!ok) {
        remove_tree(AT_FDCWD, temp);
        pack_found_clear(found);
    }
    return ok;
}

bool pack_extract_config(const char *file, const char *dir, GError **error)
{
    Archive a;
    bool stop = false;
    if (!archive_open(&a, file, error))
        return false;
    bool ok = find_config(&a);
    if (!ok)
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            "This is not a vault file.");
    int root = ok ? open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    if (ok) {
        int r = root < 0 ? errno : unpack_entry(&a, root, &stop);
        ok = !r || fail(error, r, "The vault cannot be unpacked");
    }
    if (root >= 0)
        close(root);
    archive_close(&a);
    return ok;
}

int pack_repair_percent(const char *file)
{
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    int p = fd < 0 ? 0 : repair_percent_of(fd);
    if (fd >= 0)
        close(fd);
    return p;
}

bool pack_set_repair(const char *file, int percent, const Progress *progress,
                     GError **error)
{
    int fd = open(file, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return fail(error, errno, "The file cannot be written");
    bool ok = true;
    guint64 size = repair_payload(fd);
    if (repair_percent_of(fd) > 0 || !pack_ends_well(file)) {
        /* Not before what is there has done its work. */
        g_autoptr(GError) e = NULL;
        RepairReport *r = repair_run_file(fd, REPAIR_FIX, progress, &e);
        if (r && (r->hopeless || r->fixed < r->damaged)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                                r->hopeless ? "The file is damaged beyond what its repair "
                                              "data can fix. It was left as it is."
                                            : "The file is damaged, and could not be "
                                              "repaired. Its repair data was kept.");
            ok = false;
        } else if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
            ok = stopped(error);
        }
        if (r)
            size = r->payload;
        repair_report_free(r);
        if (ok && ftruncate(fd, (off_t)size))
            ok = fail(error, errno, "The file cannot be written");
    }
    if (ok && percent > 0 && !repair_append(fd, percent, progress, error)) {
        ok = false;
        if (ftruncate(fd, (off_t)size))     /* half of it is of no use */
            g_warning("%s: incomplete repair data at the end", file);
    }
    if (ok && fsync(fd))
        ok = fail(error, errno, "The file cannot be written");
    close(fd);
    return ok;
}
