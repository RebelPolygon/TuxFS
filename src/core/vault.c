/* TuxFS - an open vault, whatever its on-disk format.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "vault.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"

G_DEFINE_QUARK(tuxfs-vault-error-quark, vault_error)

static const Backend *const backends[] = {&gocryptfs_backend, &cryfs_backend};

static const Backend *backend_for(VaultType t)
{
    return t == VAULT_GOCRYPTFS || t == VAULT_CRYFS ? backends[t] : NULL;
}

/* ---- helpers shared by the backends ------------------------------------ */

int open_regular(int dirfd, const char *name)
{
    struct stat st;
    int fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return -errno;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        return -EIO;
    }
    return fd;
}

ssize_t pread_full(int fd, void *buf, size_t n, off_t off)
{
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, (char *)buf + done, n - done, off + (off_t)done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return -errno;
        if (r == 0)
            break;
        done += (size_t)r;
    }
    return (ssize_t)done;
}

int pwrite_full(int fd, const void *buf, size_t n, off_t off)
{
    size_t done = 0;
    while (done < n) {
        ssize_t r =
            pwrite(fd, (const char *)buf + done, n - done, off + (off_t)done);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return r ? -errno : -EIO;
        done += (size_t)r;
    }
    return 0;
}

bool read_file_at(int dirfd, const char *name, size_t max, uint8_t **data,
                  size_t *len)
{
    struct stat st;
    int fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return false;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > max) {
        close(fd);
        errno = EINVAL;
        return false;
    }
    uint8_t *buf = g_malloc((size_t)st.st_size + 1);
    ssize_t n = pread_full(fd, buf, (size_t)st.st_size, 0);
    close(fd);
    if (n < 0) {
        g_free(buf);
        errno = (int)-n;
        return false;
    }
    buf[n] = 0;
    *data = buf;
    *len = (size_t)n;
    return true;
}

bool write_file_atomic(int dirfd, const char *name, const void *data,
                       size_t len, mode_t mode, GError **error)
{
    g_autofree char *tmp = g_strconcat(name, ".tmp", NULL);
    int err = 0;
    unlinkat(dirfd, tmp, 0);
    int fd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) {
        err = errno;
    } else {
        err = -pwrite_full(fd, data, len, 0);
        /* Some network filesystems refuse fsync(); that is not fatal. */
        if (!err && fsync(fd) && errno != EINVAL && errno != EOPNOTSUPP)
            err = errno;
        if (close(fd) && !err)
            err = errno;
        if (!err && renameat(dirfd, tmp, dirfd, name))
            err = errno;
        if (err)
            unlinkat(dirfd, tmp, 0);
        else
            fsync(dirfd);
    }
    if (err)
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(err),
                    "Could not write %s: %s", name, g_strerror(err));
    return !err;
}

bool dir_is_empty(int dirfd)
{
    bool empty = true;
    int fd = openat(dirfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *d = fd < 0 ? NULL : fdopendir(fd);
    if (!d) {
        if (fd >= 0)
            close(fd);
        return false;
    }
    for (struct dirent *de; empty && (de = readdir(d));)
        empty = g_str_equal(de->d_name, ".") || g_str_equal(de->d_name, "..");
    closedir(d);
    return empty;
}

void vault_entry_free(VaultEntry *e)
{
    if (e) {
        g_free(e->name);
        g_free(e);
    }
}

void vault_key_clear(VaultKey *k)
{
    secret_free(k->data, VAULT_MAX_KEY);
    k->data = NULL;
    k->len = 0;
}

/* ---- life cycle --------------------------------------------------------- */

VaultType vault_detect(const char *dir)
{
    for (size_t i = 0; i < G_N_ELEMENTS(backends); i++) {
        g_autofree char *p =
            g_build_filename(dir, backends[i]->config_name, NULL);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode))
            return backends[i]->type;
    }
    return VAULT_UNKNOWN;
}

const char *vault_type_name(VaultType t)
{
    return t == VAULT_GOCRYPTFS ? "gocryptfs" : t == VAULT_CRYFS ? "CryFS" : "?";
}

const char *const *vault_ciphers(VaultType t)
{
    return backend_for(t)->ciphers;
}

static const Backend *detect_or_fail(const char *dir, GError **error)
{
    const Backend *be = backend_for(vault_detect(dir));
    if (be)
        return be;
    if (access(dir, R_OK | X_OK))
        g_set_error(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                    "The vault's folder cannot be opened: %s.",
                    g_strerror(errno));
    else
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_CONFIG,
                            "This folder is not a gocryptfs or CryFS vault: it "
                            "has no gocryptfs.conf or cryfs.config file.");
    return NULL;
}

static void key_prepare(VaultKey *key)
{
    if (key) {
        key->data = secret_new(VAULT_MAX_KEY);
        key->len = 0;
    }
}

bool vault_create(const char *dir, const VaultCreateOptions *o,
                  const char *password, VaultKey *key, GError **error)
{
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "The folder cannot be opened: %s.", g_strerror(errno));
        return false;
    }
    bool empty = dir_is_empty(fd);
    close(fd);
    if (!empty) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_EMPTY,
                            "The folder is not empty.");
        return false;
    }
    if (!*password) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                            "The password is empty.");
        return false;
    }
    key_prepare(key);
    bool ok = backend_for(o->type)->create(dir, o, password, key, error);
    if (!ok && key)
        vault_key_clear(key);
    return ok;
}

Vault *vault_open(const char *dir, const VaultSecret *secret,
                  VaultOpenFlags flags, const char *state_dir, VaultKey *key,
                  GError **error)
{
    const Backend *be = detect_or_fail(dir, error);
    if (!be)
        return NULL;
    if (access(dir, W_OK))
        flags |= VAULT_OPEN_READ_ONLY;
    key_prepare(key);
    Vault *v = be->open(dir, secret, flags, state_dir, key, error);
    if (!v && key)
        vault_key_clear(key);
    return v;
}

bool vault_derive_key(const char *dir, const VaultSecret *secret, VaultKey *key,
                      GError **error)
{
    const Backend *be = detect_or_fail(dir, error);
    if (!be)
        return false;
    key_prepare(key);
    bool ok = be->derive(dir, secret, key, error);
    if (!ok)
        vault_key_clear(key);
    return ok;
}

bool vault_change_password(const char *dir, const VaultSecret *old,
                           const char *new_password, VaultKey *key,
                           GError **error)
{
    const Backend *be = detect_or_fail(dir, error);
    if (!be)
        return false;
    if (!*new_password) {
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_PASSWORD,
                            "The new password is empty.");
        return false;
    }
    key_prepare(key);
    bool ok = be->change_password(dir, old, new_password, key, error);
    if (!ok && key)
        vault_key_clear(key);
    return ok;
}

static bool require_gocryptfs(const char *dir, GError **error)
{
    const Backend *be = detect_or_fail(dir, error);
    if (be && be->type != VAULT_GOCRYPTFS)
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_UNSUPPORTED,
                            "CryFS has no recovery key. Keep a copy of "
                            "cryfs.config and remember its password instead.");
    return be && be->type == VAULT_GOCRYPTFS;
}

char *vault_recovery_key(const char *dir, const VaultSecret *secret,
                         GError **error)
{
    return require_gocryptfs(dir, error)
               ? gocryptfs_recovery_key(dir, secret, error)
               : NULL;
}

bool vault_reset_password(const char *dir, const char *recovery_key,
                          const char *new_password, GError **error)
{
    return require_gocryptfs(dir, error) &&
           gocryptfs_reset_password(dir, recovery_key, new_password, error);
}

void vault_base_init(Vault *v, const Backend *be, const char *dir,
                     bool read_only)
{
    v->be = be;
    v->refs = 1;
    v->dir = g_strdup(dir);
    v->read_only = read_only;
    v->last_use = g_get_monotonic_time();
    g_rw_lock_init(&v->life);
    g_mutex_init(&v->damage_lock);
}

Vault *vault_ref(Vault *v)
{
    g_atomic_int_inc(&v->refs);
    return v;
}

void vault_unref(Vault *v)
{
    if (!v || !g_atomic_int_dec_and_test(&v->refs))
        return;
    vault_lock(v);
    g_rw_lock_clear(&v->life);
    g_mutex_clear(&v->damage_lock);
    g_free(v->last_damage);
    g_free(v->cipher);
    g_free(v->dir);
    v->be->free(v);
}

int vault_lock(Vault *v)
{
    int r = 0;
    g_rw_lock_writer_lock(&v->life);
    if (!v->locked) {
        r = v->be->shutdown(v);
        v->locked = true;
    }
    g_rw_lock_writer_unlock(&v->life);
    return r;
}

bool vault_is_locked(Vault *v)
{
    g_rw_lock_reader_lock(&v->life);
    bool locked = v->locked;
    g_rw_lock_reader_unlock(&v->life);
    return locked;
}

VaultType   vault_type(const Vault *v) { return v->be->type; }
bool        vault_read_only(const Vault *v) { return v->read_only; }
const char *vault_dir(const Vault *v) { return v->dir; }
const char *vault_cipher(const Vault *v) { return v->cipher; }

gint64 vault_last_use(const Vault *v)
{
    return __atomic_load_n(&v->last_use, __ATOMIC_RELAXED);
}

guint vault_generation(const Vault *v)
{
    return __atomic_load_n(&v->generation, __ATOMIC_RELAXED);
}

guint vault_damage_count(const Vault *v)
{
    return __atomic_load_n(&v->damage_count, __ATOMIC_RELAXED);
}

void vault_report_damage(Vault *v, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *msg = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_mutex_lock(&v->damage_lock);
    g_free(v->last_damage);
    v->last_damage = msg;
    __atomic_add_fetch(&v->damage_count, 1, __ATOMIC_RELAXED);
    g_mutex_unlock(&v->damage_lock);
}

char *vault_last_damage(Vault *v)
{
    g_mutex_lock(&v->damage_lock);
    char *s = g_strdup(v->last_damage);
    g_mutex_unlock(&v->damage_lock);
    return s;
}

/* ---- files -------------------------------------------------------------- */

/* Paths handed to backends are clean: "/a/b", never "//", "/a/" or "..". */
static bool path_ok(const char *p)
{
    if (*p != '/')
        return false;
    if (!p[1])
        return true;
    while (*p) {
        const char *start = ++p;        /* skip the slash */
        while (*p && *p != '/')
            p++;
        size_t n = (size_t)(p - start);
        if (n == 0 || (n == 1 && start[0] == '.') ||
            (n == 2 && start[0] == '.' && start[1] == '.'))
            return false;
    }
    return true;
}

enum { LOOK = 0, USE = 1, CHANGE = 2 };

static int enter(Vault *v, int what, const char *path)
{
    if (path && !path_ok(path))
        return -EINVAL;
    if (what == CHANGE && v->read_only)
        return -EROFS;
    g_rw_lock_reader_lock(&v->life);
    if (v->locked) {
        g_rw_lock_reader_unlock(&v->life);
        return -ENODEV;
    }
    if (what != LOOK)
        __atomic_store_n(&v->last_use, g_get_monotonic_time(),
                         __ATOMIC_RELAXED);
    if (what == CHANGE)
        __atomic_add_fetch(&v->generation, 1, __ATOMIC_RELAXED);
    return 0;
}

#define CALL(v, what, path, expr)                                              \
    int r_ = enter(v, what, path);                                             \
    if (r_)                                                                    \
        return r_;                                                             \
    typeof(expr) ret_ = (expr);                                                \
    g_rw_lock_reader_unlock(&(v)->life);                                       \
    return ret_

int vault_stat(Vault *v, const char *path, struct stat *st)
{
    CALL(v, LOOK, path, v->be->stat(v, path, st));
}

int vault_list(Vault *v, const char *path, bool stats, GPtrArray **out)
{
    *out = NULL;
    GPtrArray *a =
        g_ptr_array_new_with_free_func((GDestroyNotify)vault_entry_free);
    int r = enter(v, LOOK, path);
    if (!r) {
        r = v->be->list(v, path, stats, a);
        g_rw_lock_reader_unlock(&v->life);
    }
    if (r)
        g_ptr_array_unref(a);
    else
        *out = a;
    return r;
}

int vault_mkdir(Vault *v, const char *path, mode_t mode)
{
    CALL(v, CHANGE, path, v->be->mkdir(v, path, mode & 07777));
}

int vault_rmdir(Vault *v, const char *path)
{
    if (!path[0] || !path[1])
        return -EBUSY;
    CALL(v, CHANGE, path, v->be->rmdir(v, path));
}

int vault_unlink(Vault *v, const char *path)
{
    CALL(v, CHANGE, path, v->be->unlink(v, path));
}

int vault_rename(Vault *v, const char *from, const char *to, unsigned flags)
{
    if (!path_ok(to))
        return -EINVAL;
    if (!from[0] || !from[1] || !to[1])
        return -EBUSY;
    if (g_str_equal(from, to)) {
        struct stat st;
        return flags & RENAME_NOREPLACE ? -EEXIST : vault_stat(v, from, &st);
    }
    if (vault_path_within(to, from))
        return -EINVAL;
    CALL(v, CHANGE, from, v->be->rename(v, from, to, flags));
}

int vault_symlink(Vault *v, const char *target, const char *path)
{
    if (!*target)
        return -ENOENT;
    if (strlen(target) >= PATH_MAX)
        return -ENAMETOOLONG;
    CALL(v, CHANGE, path, v->be->symlink(v, target, path));
}

int vault_readlink(Vault *v, const char *path, char **target)
{
    CALL(v, LOOK, path, v->be->readlink(v, path, target));
}

int vault_link(Vault *v, const char *from, const char *to)
{
    if (!path_ok(to))
        return -EINVAL;
    if (!v->be->link)
        return -EPERM;
    CALL(v, CHANGE, from, v->be->link(v, from, to));
}

int vault_chmod(Vault *v, const char *path, mode_t mode)
{
    CALL(v, CHANGE, path, v->be->chmod(v, path, mode & 07777));
}

int vault_chown(Vault *v, const char *path, uid_t uid, gid_t gid)
{
    CALL(v, CHANGE, path, v->be->chown(v, path, uid, gid));
}

int vault_utimens(Vault *v, const char *path, const struct timespec ts[2])
{
    CALL(v, CHANGE, path, v->be->utimens(v, path, ts));
}

int vault_statvfs(Vault *v, struct statvfs *st)
{
    CALL(v, LOOK, NULL, v->be->statvfs(v, st));
}

int vault_sync(Vault *v)
{
    if (v->read_only)
        return 0;
    CALL(v, LOOK, NULL, v->be->sync(v));
}

int vault_unwritten(Vault *v)
{
    return __atomic_load_n(&v->unwritten, __ATOMIC_RELAXED);
}

bool vault_rolled_back(Vault *v)
{
    return __atomic_load_n(&v->rolled_back, __ATOMIC_RELAXED);
}

void vault_accept_state(Vault *v)
{
    if (enter(v, LOOK, NULL))
        return;
    if (v->be->accept_state)
        v->be->accept_state(v);
    g_rw_lock_reader_unlock(&v->life);
    __atomic_store_n(&v->damage_count, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&v->rolled_back, false, __ATOMIC_RELAXED);
}

int vault_file_open(Vault *v, const char *path, int flags, mode_t mode,
                    VaultFile **out)
{
    bool writable = (flags & O_ACCMODE) != O_RDONLY;
    *out = NULL;
    if ((flags & (O_CREAT | O_TRUNC)) && !writable)
        flags |= O_RDWR;
    int r = enter(v, writable || (flags & (O_CREAT | O_TRUNC)) ? CHANGE : USE,
                  path);
    if (r)
        return r;
    r = v->be->file_open(v, path, flags, mode & 07777, out);
    g_rw_lock_reader_unlock(&v->life);
    if (!r) {
        (*out)->v = vault_ref(v);
        (*out)->writable = writable;
    }
    return r;
}

ssize_t vault_file_read(VaultFile *f, void *buf, size_t n, off_t off)
{
    if (off < 0)
        return -EINVAL;
    if (!n)
        return 0;
    CALL(f->v, USE, NULL, f->v->be->file_read(f, buf, n, off));
}

ssize_t vault_file_write(VaultFile *f, const void *buf, size_t n, off_t off)
{
    if (!f->writable)
        return -EBADF;
    if (off < 0 || n > G_MAXSSIZE || off > G_MAXINT64 - (off_t)n)
        return -EFBIG;
    if (!n)
        return 0;
    CALL(f->v, CHANGE, NULL, f->v->be->file_write(f, buf, n, off));
}

int vault_file_truncate(VaultFile *f, off_t size)
{
    if (!f->writable)
        return -EBADF;
    if (size < 0)
        return -EINVAL;
    CALL(f->v, CHANGE, NULL, f->v->be->file_truncate(f, size));
}

int vault_file_stat(VaultFile *f, struct stat *st)
{
    CALL(f->v, LOOK, NULL, f->v->be->file_stat(f, st));
}

int vault_file_flush(VaultFile *f)
{
    if (!f->writable || !f->v->be->file_flush)
        return 0;
    CALL(f->v, LOOK, NULL, f->v->be->file_flush(f));
}

int vault_file_sync(VaultFile *f)
{
    CALL(f->v, LOOK, NULL, f->v->be->file_sync(f));
}

int vault_file_close(VaultFile *f)
{
    Vault *v = f->v;
    g_rw_lock_reader_lock(&v->life);
    int r = v->be->file_close(f, !v->locked);
    g_rw_lock_reader_unlock(&v->life);
    vault_unref(v);
    return r;
}

/* ---- conveniences -------------------------------------------------------- */

int vault_load(Vault *v, const char *path, size_t max_size, GBytes **out)
{
    VaultFile *f;
    struct stat st;
    int r = vault_file_open(v, path, O_RDONLY, 0, &f);
    *out = NULL;
    if (r)
        return r;
    r = vault_file_stat(f, &st);
    if (!r && ((max_size && (uint64_t)st.st_size > max_size) ||
               st.st_size > G_MAXSSIZE / 2))
        r = -EFBIG;
    if (!r) {
        size_t size = (size_t)st.st_size, done = 0;
        uint8_t *buf = g_try_malloc(size + 1);
        if (!buf)
            r = -ENOMEM;
        while (!r && done < size) {
            ssize_t n = vault_file_read(f, buf + done, MIN(size - done, 1 << 20),
                                        (off_t)done);
            if (n < 0)
                r = (int)n;
            else if (n == 0)
                break;
            else
                done += (size_t)n;
        }
        if (r) {
            g_free(buf);
        } else {
            buf[done] = 0;      /* handy for text; not part of the size */
            *out = g_bytes_new_take(buf, done);
        }
    }
    vault_file_close(f);
    return r;
}

int vault_store(Vault *v, const char *path, const void *data, size_t len)
{
    g_autofree char *dir = vault_path_parent(path);
    g_autofree char *base =
        g_strdup_printf(".tuxfs-%08x%08x.tmp", g_random_int(), g_random_int());
    g_autofree char *tmp = vault_path_join(dir, base);
    struct stat st;
    mode_t mode = 0600;
    VaultFile *f;
    if (vault_stat(v, path, &st) == 0)
        mode = st.st_mode & 0777;
    int r = vault_file_open(v, tmp, O_WRONLY | O_CREAT | O_EXCL, mode, &f);
    if (r)
        return r;
    for (size_t off = 0; !r && off < len;) {
        ssize_t n = vault_file_write(f, (const char *)data + off,
                                     MIN(len - off, 1 << 20), (off_t)off);
        if (n < 0)
            r = (int)n;
        else
            off += (size_t)n;
    }
    if (!r)
        r = vault_file_sync(f);
    int c = vault_file_close(f);
    if (!r)
        r = c;
    if (!r)
        r = vault_rename(v, tmp, path, 0);
    if (r)
        vault_unlink(v, tmp);
    return r;
}

char *vault_path_join(const char *dir, const char *name)
{
    return g_strconcat(dir, dir[0] && dir[1] ? "/" : "", name, NULL);
}

char *vault_path_parent(const char *path)
{
    const char *slash = strrchr(path, '/');
    return !slash || slash == path ? g_strdup("/")
                                   : g_strndup(path, (gsize)(slash - path));
}

const char *vault_path_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

bool vault_path_within(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    if (n == 1)
        return true;
    return !strncmp(path, dir, n) && (!path[n] || path[n] == '/');
}
