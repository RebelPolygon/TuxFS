/* TuxFS - command-line driver for the tests. Password comes from $PASS.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <signal.h>

#include "core/crypto.h"
#include "core/mount.h"
#include "core/ops.h"
#include "core/pack.h"
#include "core/repair.h"
#include "core/vault.h"

static const char *state_dir;
static VaultOpenFlags open_flags;

static G_NORETURN void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void must(int r, const char *what, const char *path)
{
    if (r)
        die("%s %s: %s", what, path, g_strerror(-r));
}

static Vault *open_vault(const char *dir)
{
    GError *e = NULL;
    VaultSecret s = {.password = g_getenv("PASS") ?: "test"};
    g_autofree uint8_t *raw = NULL;
    if (g_getenv("KEYHEX")) {
        s.password = NULL;
        s.key_len = strlen(g_getenv("KEYHEX")) / 2;
        raw = g_malloc(s.key_len);
        hex_decode(g_getenv("KEYHEX"), raw, s.key_len);
        s.key = raw;
    }
    Vault *v = vault_open(dir, &s, open_flags, state_dir, NULL, &e);
    if (!v)
        die("open: %s (%s %d)", e->message, g_quark_to_string(e->domain), e->code);
    return v;
}

/* Takes the place of the C library's, for replacing block files. After RENAMES_LEFT of
 * them the device is gone, or with THEN_DIE set, the program. */
int renameat(int a, const char *x, int b, const char *y)
{
    static int left = -2;
    if (left == -2)
        left = g_getenv("RENAMES_LEFT") ? atoi(g_getenv("RENAMES_LEFT")) : -1;
    if (!left && g_getenv("THEN_DIE"))
        _exit(77);
    if (!left) {
        errno = EIO;
        return -1;
    }
    left -= left > 0;
    return (int)syscall(SYS_renameat2, a, x, b, y, 0);
}

/* Damage as from a failing disk leaves no trace in the time of the last change, which tests
 * cannot set. With SAME_CTIME set, all files have the same. */
int fstatat(int dir, const char *name, struct stat *st, int flags)
{
    long r = syscall(SYS_newfstatat, dir, name, st, flags);
    if (!r && g_getenv("SAME_CTIME"))
        st->st_ctim = (struct timespec){1, 1};
    return (int)r;
}

static void ignore_total(gpointer data, guint64 bytes)
{
}

/* Runs the command in MEANWHILE once, while a vault is being repaired. */
static bool run_meanwhile(gpointer data, guint64 bytes)
{
    static bool done;
    const char *cmd = g_getenv("MEANWHILE");
    if (!done && cmd && system(cmd))
        die("%s: failed", cmd);
    done = true;
    return true;
}

static int by_name(gconstpointer a, gconstpointer b)
{
    return strcmp((*(VaultEntry **)a)->name, (*(VaultEntry **)b)->name);
}

/* One line per item: type mode size mtime digest-or-target path */
static void tree(Vault *v, const char *path, bool times)
{
    GPtrArray *l;
    must(vault_list(v, path, true, &l), "list", path);
    g_ptr_array_sort(l, by_name);
    for (guint i = 0; i < l->len; i++) {
        VaultEntry *e = l->pdata[i];
        g_autofree char *p = vault_path_join(path, e->name), *extra = NULL;
        struct stat st;
        must(vault_stat(v, p, &st), "stat", p);
        if (st.st_size != e->st.st_size && !S_ISDIR(st.st_mode))
            die("size mismatch between list and stat: %s", p);
        long long size = S_ISREG(st.st_mode) ? (long long)st.st_size : 0;
        if (S_ISREG(st.st_mode)) {
            GChecksum *c = g_checksum_new(G_CHECKSUM_SHA256);
            VaultFile *f;
            static uint8_t buf[300000];
            off_t off = 0;
            ssize_t n;
            must(vault_file_open(v, p, O_RDONLY, 0, &f), "open", p);
            size_t chunk = (size_t)g_random_int_range(1, sizeof buf);
            while ((n = vault_file_read(f, buf, chunk, off)) > 0) {
                g_checksum_update(c, buf, n);
                off += n;
            }
            must((int)n, "read", p);
            if (off != st.st_size)
                die("%s: read %lld bytes, size says %lld", p, (long long)off, (long long)st.st_size);
            must(vault_file_close(f), "close", p);
            extra = g_strdup(g_checksum_get_string(c));
            g_checksum_free(c);
        } else if (S_ISLNK(st.st_mode)) {
            must(vault_readlink(v, p, &extra), "readlink", p);
        } else {
            extra = g_strdup("-");
        }
        printf("%c %04o %lld %lld %s %s\n", S_ISDIR(st.st_mode) ? 'd' : S_ISLNK(st.st_mode) ? 'l' : 'f',
               S_ISLNK(st.st_mode) ? 0777 : st.st_mode & 07777, size, times ? (long long)st.st_mtime : 0, extra, p);
        if (S_ISDIR(st.st_mode))
            tree(v, p, times);
    }
    g_ptr_array_unref(l);
}

static void import(Vault *v, const char *host, const char *path)
{
    DIR *d = opendir(host);
    if (!d)
        die("%s: %s", host, g_strerror(errno));
    for (struct dirent *de; (de = readdir(d));) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        g_autofree char *h = g_strconcat(host, "/", de->d_name, NULL), *p = vault_path_join(path, de->d_name);
        struct stat st;
        if (lstat(h, &st))
            die("%s: %s", h, g_strerror(errno));
        if (S_ISDIR(st.st_mode)) {
            must(vault_mkdir(v, p, st.st_mode & 07777), "mkdir", p);
            import(v, h, p);
        } else if (S_ISLNK(st.st_mode)) {
            char t[4097];
            ssize_t n = readlink(h, t, 4096);
            t[n] = 0;
            must(vault_symlink(v, t, p), "symlink", p);
        } else {
            VaultFile *f;
            static uint8_t buf[300000];
            int fd = open(h, O_RDONLY);
            off_t off = 0;
            ssize_t n;
            size_t chunk = (size_t)g_random_int_range(1, sizeof buf);
            must(vault_file_open(v, p, O_WRONLY | O_CREAT | O_EXCL, st.st_mode & 07777, &f), "create", p);
            while ((n = read(fd, buf, chunk)) > 0) {
                ssize_t w = vault_file_write(f, buf, (size_t)n, off);
                if (w != n)
                    die("write %s: %zd", p, w);
                off += n;
            }
            close(fd);
            must(vault_file_close(f), "close", p);
        }
        struct timespec ts[2] = {st.st_atim, st.st_mtim};
        must(vault_utimens(v, p, ts), "utimens", p);
    }
    closedir(d);
}

static void remove_all(Vault *v, const char *path)
{
    GPtrArray *l;
    must(vault_list(v, path, false, &l), "list", path);
    for (guint i = 0; i < l->len; i++) {
        VaultEntry *e = l->pdata[i];
        g_autofree char *p = vault_path_join(path, e->name);
        if (S_ISDIR(e->st.st_mode)) {
            remove_all(v, p);
            must(vault_rmdir(v, p), "rmdir", p);
        } else {
            must(vault_unlink(v, p), "unlink", p);
        }
    }
    g_ptr_array_unref(l);
}

/* ---- random operations, mirrored on a plain directory ------------------- */

static char *model;
static char *names[24];

/* Symlinks get names of their own, so that no path ever leads through one:
 * the plain directory would follow it, the vault leaves that to the kernel. */
static char *random_path(GRand *r, bool link)
{
    GString *s = g_string_new("");
    int depth = g_rand_int_range(r, 1, 4);
    for (int i = 0; i < depth; i++)
        g_string_append_printf(s, "/%s", names[g_rand_int_range(r, 0, G_N_ELEMENTS(names))]);
    if (link)
        g_string_append(s, ".lnk");
    return g_string_free(s, FALSE);
}

static off_t random_offset(GRand *r)
{
    static const int edges[] = {0, 1, 4095, 4096, 4097, 8192, 16290, 16298, 16384, 32580, 65536, 131072, 262144};
    int e = edges[g_rand_int_range(r, 0, G_N_ELEMENTS(edges))];
    if (g_rand_int_range(r, 0, 3)) {
        e += g_rand_int_range(r, -20, 20);
        return MAX(0, e);
    }
    return g_rand_int_range(r, 0, 300000);
}

static void compare(int mine, int ref, const char *op, const char *a, const char *b, guint32 seed, int i)
{
    /* ext4 and tmpfs may say ENOTEMPTY or EEXIST. */
    if (mine == -EEXIST && ref == -ENOTEMPTY)
        mine = ref;
    if (mine != ref)
        die("seed %u step %d: %s %s %s: got %s, expected %s", seed, i, op, a, b ? b : "",
            mine < 0 ? g_strerror(-mine) : "ok", ref < 0 ? g_strerror(-ref) : "ok");
}

#define REF(x) ((x) < 0 ? -errno : 0)

typedef struct { VaultFile *f; int fd; } Handle;

static void fuzz(Vault **vp, const char *dir, guint32 seed, int steps)
{
    GRand *r = g_rand_new_with_seed(seed);
    static uint8_t buf[200000], got[200000], want[200000];
    Handle open_files[6] = {0};
    Vault *v = *vp;
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        names[i] = i < 16 ? g_strdup_printf("%c%zu", 'a' + (char)i, i)
                 : i < 20 ? g_strnfill(150 + 20 * (i - 16), 'A' + (char)i)       /* long names */
                          : g_strdup_printf("ünï %zu 日本", i);
    for (int i = 0; i < steps; i++) {
        int op = g_rand_int_range(r, 0, 100);
        bool link = (op >= 42 && op < 90 && !g_rand_int_range(r, 0, 5)) || (op >= 82 && op < 87);
        g_autofree char *p = random_path(r, link), *q = random_path(r, link);
        g_autofree char *mp = g_strconcat(model, p, NULL), *mq = g_strconcat(model, q, NULL);
        if (op < 12) {
            compare(vault_mkdir(v, p, 0755), REF(mkdir(mp, 0755)), "mkdir", p, NULL, seed, i);
        } else if (op < 32) {               /* open, touch a range, close */
            VaultFile *f = NULL;
            int flags = O_RDWR | (g_rand_int_range(r, 0, 4) ? O_CREAT : 0) | (g_rand_int_range(r, 0, 6) ? 0 : O_TRUNC) |
                        (g_rand_int_range(r, 0, 8) ? 0 : O_EXCL);
            int fd = open(mp, flags, 0644), e = fd < 0 ? -errno : 0;
            int m = vault_file_open(v, p, flags, 0644, &f);
            compare(m, e, "open", p, NULL, seed, i);
            if (fd < 0)
                continue;
            for (int k = g_rand_int_range(r, 1, 5); k > 0; k--) {
                off_t off = random_offset(r);
                size_t n = (size_t)g_rand_int_range(r, 1, g_rand_int_range(r, 0, 4) ? 6000 : sizeof buf);
                int what = g_rand_int_range(r, 0, 5);
                if (what < 2) {
                    for (size_t b = 0; b < n; b++)
                        buf[b] = (uint8_t)g_rand_int(r);
                    ssize_t a = vault_file_write(f, buf, n, off), b = pwrite(fd, buf, n, off);
                    if (a != b)
                        die("seed %u step %d: write %s off %lld n %zu: %zd", seed, i, p, (long long)off, n, a);
                } else if (what < 4) {
                    ssize_t a = vault_file_read(f, got, n, off), b = pread(fd, want, n, off);
                    if (a != b || memcmp(got, want, (size_t)b))
                        die("seed %u step %d: read %s off %lld n %zu: got %zd want %zd%s", seed, i, p, (long long)off, n,
                            a, b, a == b ? " (content differs)" : "");
                } else {
                    compare(vault_file_truncate(f, off), REF(ftruncate(fd, off)), "truncate", p, NULL, seed, i);
                }
                struct stat a, b;
                must(vault_file_stat(f, &a), "fstat", p);
                fstat(fd, &b);
                if (a.st_size != b.st_size)
                    die("seed %u step %d: size of %s: got %lld want %lld", seed, i, p, (long long)a.st_size, (long long)b.st_size);
            }
            int slot = g_rand_int_range(r, 0, 12);
            if (slot < 6) {             /* keep it open across other operations */
                if (open_files[slot].f) {
                    must(vault_file_close(open_files[slot].f), "close", "");
                    close(open_files[slot].fd);
                }
                open_files[slot] = (Handle){f, fd};
            } else {
                must(vault_file_close(f), "close", p);
                close(fd);
            }
        } else if (op < 42) {               /* use a file that stayed open */
            Handle *h = &open_files[g_rand_int_range(r, 0, 6)];
            if (!h->f)
                continue;
            off_t off = random_offset(r);
            size_t n = (size_t)g_rand_int_range(r, 1, 9000);
            memset(buf, i & 255, n);
            if (vault_file_write(h->f, buf, n, off) != pwrite(h->fd, buf, n, off))
                die("seed %u step %d: write to open file", seed, i);
            off = random_offset(r);
            ssize_t a = vault_file_read(h->f, got, 9000, off), b = pread(h->fd, want, 9000, off);
            if (a != b || memcmp(got, want, (size_t)b))
                die("seed %u step %d: read from open file: %zd vs %zd", seed, i, a, b);
        } else if (op < 52) {
            compare(vault_unlink(v, p), REF(unlink(mp)), "unlink", p, NULL, seed, i);
        } else if (op < 60) {
            compare(vault_rmdir(v, p), REF(rmdir(mp)), "rmdir", p, NULL, seed, i);
        } else if (op < 82) {
            unsigned fl = g_rand_int_range(r, 0, 4) ? 0 : RENAME_NOREPLACE;
            if (vault_path_within(q, p) || vault_path_within(p, q))
                continue;                   /* error precedence differs between filesystems */
            compare(vault_rename(v, p, q, fl), REF(renameat2(AT_FDCWD, mp, AT_FDCWD, mq, fl)), "rename", p, q, seed, i);
        } else if (op < 87) {
            compare(vault_symlink(v, q, p), REF(symlink(q, mp)), "symlink", p, q, seed, i);
        } else if (op < 90) {
            struct stat a, b;
            int m = vault_stat(v, p, &a), e = REF(lstat(mp, &b));
            compare(m, e, "stat", p, NULL, seed, i);
            if (!m && (a.st_mode != b.st_mode || (S_ISREG(a.st_mode) && a.st_size != b.st_size)))
                die("seed %u step %d: stat %s: mode %o/%o size %lld/%lld", seed, i, p, a.st_mode, b.st_mode,
                    (long long)a.st_size, (long long)b.st_size);
        } else if (op < 93) {
            struct stat b;
            if (lstat(mp, &b) || S_ISLNK(b.st_mode))
                continue;
            mode_t mode = S_ISDIR(b.st_mode) ? 0750 : 0640;
            compare(vault_chmod(v, p, mode), REF(chmod(mp, mode)), "chmod", p, NULL, seed, i);
        } else if (op < 97) {
            struct timespec ts[2] = {{g_rand_int_range(r, 1, 2000000000), 0}, {g_rand_int_range(r, 1, 2000000000), 0}};
            compare(vault_utimens(v, p, ts), REF(utimensat(AT_FDCWD, mp, ts, AT_SYMLINK_NOFOLLOW)), "utimens", p, NULL, seed, i);
        } else if (op < 99) {
            must(vault_sync(v), "sync", "");
        } else {                            /* lock and reopen */
            for (size_t k = 0; k < G_N_ELEMENTS(open_files); k++)
                if (open_files[k].f) {
                    must(vault_file_close(open_files[k].f), "close", "");
                    close(open_files[k].fd);
                    open_files[k].f = NULL;
                }
            must(vault_lock(v), "lock", "");
            vault_unref(v);
            *vp = v = open_vault(dir);
        }
        if (vault_damage_count(v))
            die("seed %u step %d: damage reported: %s", seed, i, vault_last_damage(v));
    }
    for (size_t k = 0; k < G_N_ELEMENTS(open_files); k++)
        if (open_files[k].f) {
            must(vault_file_close(open_files[k].f), "close", "");
            close(open_files[k].fd);
        }
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++)
        g_free(names[i]);
    g_rand_free(r);
}

/* ---- crash test ----------------------------------------------------------- */

/* Files describe themselves: the first 8 bytes are a key that the size and the
 * rest follow from. "keep-N" files are only ever renamed, so none may vanish. */
#define KEEPERS 40

static size_t content_of(guint64 key, uint8_t *buf)
{
    size_t n = 8 + (key * 2654435761u >> 7) % (key % 5 ? 3000 : 60000);
    memcpy(buf, &key, 8);
    guint64 x = key * 0x9e3779b97f4a7c15u | 1;
    for (size_t i = 8; i < n; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        buf[i] = (uint8_t)x;
    }
    return n;
}

static void churn(Vault *v, guint32 seed)
{
    static uint8_t buf[70000];
    GRand *r = g_rand_new_with_seed(seed);
    char *where[KEEPERS];
    for (int d = 0; d < 4; d++) {
        g_autofree char *p = g_strdup_printf("/d%d", d);
        vault_mkdir(v, p, 0755);
    }
    for (int i = 0; i < KEEPERS; i++) {
        where[i] = NULL;
        for (int d = 0; d < 4; d++) {
            g_autofree char *p = g_strdup_printf("/d%d/keep-%d", d, i);
            struct stat st;
            if (!vault_stat(v, p, &st))
                where[i] = g_strdup(p);
        }
        if (!where[i]) {
            where[i] = g_strdup_printf("/d0/keep-%d", i);
            must(vault_store(v, where[i], buf, content_of((guint64)i + 1, buf)), "store", where[i]);
        }
    }
    must(vault_sync(v), "sync", "");
    puts("ready");
    fflush(stdout);
    for (int n = 0;; n++) {
        int op = g_rand_int_range(r, 0, 10);
        g_autofree char *p = g_strdup_printf("/d%d/file number %d", g_rand_int_range(r, 0, 4), g_rand_int_range(r, 0, 500));
        g_autofree char *q = g_strdup_printf("/d%d/file number %d", g_rand_int_range(r, 0, 4), g_rand_int_range(r, 0, 500));
        if (op < 5) {
            VaultFile *f;
            guint64 key = ((guint64)g_rand_int(r) << 20) + (guint64)n + 1000;
            size_t len = content_of(key, buf);
            must(vault_file_open(v, p, O_WRONLY | O_CREAT | O_TRUNC, 0644, &f), "open", p);
            for (size_t off = 0; off < len; off += 7000)
                if (vault_file_write(f, buf + off, MIN(7000, len - off), (off_t)off) < 0)
                    die("write");
            must(vault_file_close(f), "close", p);
        } else if (op < 7) {
            vault_rename(v, p, q, 0);
        } else if (op < 8) {
            vault_unlink(v, p);
        } else {
            int i = g_rand_int_range(r, 0, KEEPERS);
            char *to = g_strdup_printf("/d%d/keep-%d", g_rand_int_range(r, 0, 4), i);
            must(vault_rename(v, where[i], to, 0), "rename", to);
            g_free(where[i]);
            where[i] = to;
        }
        if (!g_rand_int_range(r, 0, 6))
            must(vault_sync(v), "sync", "");
    }
}

/* After a kill, the one file that was being written may be cut short. With gocryptfs, its last
 * block can also be half written; the format has nothing against that, while CryFS has a
 * journal. That file is deleted, so that the next kill can be judged by itself. All others
 * have to be whole, and none of those that are only moved around may be lost. */
static int torn;

static void verify(Vault *v)
{
    static uint8_t want[70000];
    int whole = 0, cut = 0, kept[KEEPERS] = {0};
    for (int d = 0; d < 4; d++) {
        g_autofree char *dir = g_strdup_printf("/d%d", d);
        g_autoptr(GPtrArray) l = NULL;
        must(vault_list(v, dir, true, &l), "list", dir);
        for (guint i = 0; i < l->len; i++) {
            const VaultEntry *e = l->pdata[i];
            g_autofree char *p = vault_path_join(dir, e->name);
            g_autoptr(GBytes) b = NULL;
            guint64 key = 0;
            size_t n = 0;
            int keeper = -1, r = vault_load(v, p, 0, &b);
            if (r != -EIO || vault_type(v) != VAULT_GOCRYPTFS)
                must(r, "load", p);
            const void *data = b ? g_bytes_get_data(b, &n) : NULL;
            if (n >= 8)
                memcpy(&key, data, 8);
            const bool good = n >= 8 && content_of(key, want) == n && !memcmp(want, data, n);
            if (sscanf(e->name, "keep-%d", &keeper) == 1) {
                if (!good || key != (guint64)keeper + 1)
                    die("%s is damaged", p);
                kept[keeper]++;
            }
            if (good) {
                whole++;
                continue;
            }
            r ? torn++ : cut++;
            must(vault_unlink(v, p), "unlink", p);
        }
    }
    for (int i = 0; i < KEEPERS; i++)
        if (kept[i] != 1)
            die("keep-%d is there %d times", i, kept[i]);
    if (cut + torn > 1)
        die("%d files cut short and %d torn by one kill", cut, torn);
    printf("%d files whole, %d cut short, %d torn\n", whole, cut, torn);
}

/* ---- many threads at once --------------------------------------------------
 * For what only goes wrong when two things happen in the same microsecond. Use
 * a folder on a file system that hands out inode numbers again, such as ext4;
 * tmpfs never does. */

#define WRITERS 8
#define LOOKERS 2

typedef struct {
    Vault *v;
    int    id, steps;
} Stress;

static gint stress_running;

static void put(Vault *v, const char *path, guint64 key, bool unlinked)
{
    g_autofree uint8_t *buf = g_malloc(70000);
    size_t len = content_of(key, buf);
    VaultFile *f;
    must(vault_file_open(v, path, O_RDWR | O_CREAT | O_EXCL, 0644, &f), "open", path);
    if (unlinked)
        must(vault_unlink(v, path), "unlink", path);
    for (size_t off = 0; off < len; off += 30000)
        if (vault_file_write(f, buf + off, MIN(30000, len - off), (off_t)off) < 0)
            die("write %s", path);
    must(vault_file_close(f), "close", path);
}

static void expect(Vault *v, const char *path, guint64 key)
{
    g_autofree uint8_t *buf = g_malloc(70000);
    size_t len = content_of(key, buf);
    GBytes *b;
    must(vault_load(v, path, 0, &b), "load", path);
    if (g_bytes_get_size(b) != len || memcmp(g_bytes_get_data(b, NULL), buf, len))
        die("%s has the wrong content", path);
    g_bytes_unref(b);
}

/* Files that are deleted while they are open, between files that stay. */
static gpointer stress_files(gpointer data)
{
    Stress *s = data;
    guint64 kept[40] = {0};
    for (int n = 0; n < s->steps; n++) {
        int i = n % (int)G_N_ELEMENTS(kept);
        g_autofree char *gone = g_strdup_printf("/s%d/gone", s->id);
        g_autofree char *stay = g_strdup_printf("/s%d/stays %d", s->id, i);
        guint64 key = ((guint64)(s->id + 1) << 32) + (guint64)n * 7 + 1;
        put(s->v, gone, key + 1, true);
        if (kept[i]) {
            expect(s->v, stay, kept[i]);
            must(vault_unlink(s->v, stay), "unlink", stay);
        }
        put(s->v, stay, kept[i] = key, false);
    }
    for (int i = 0; i < (int)G_N_ELEMENTS(kept); i++)
        if (kept[i]) {
            g_autofree char *stay = g_strdup_printf("/s%d/stays %d", s->id, i);
            expect(s->v, stay, kept[i]);
        }
    g_atomic_int_add(&stress_running, -1);
    return NULL;
}

/* A folder that is renamed and made anew all the time. */
static gpointer stress_folders(gpointer data)
{
    Stress *s = data;
    for (int n = 0; n < s->steps; n++) {
        g_autofree char *in = g_strdup_printf("/x/item %d", n);
        g_autofree char *moved = g_strdup_printf("/moved %d", n);
        g_autofree char *there = g_strdup_printf("%s/item %d", moved, n);
        GPtrArray *l;
        must(vault_mkdir(s->v, "/x", 0755), "mkdir", "/x");
        put(s->v, in, (guint64)n + 1, false);
        must(vault_rename(s->v, "/x", moved, 0), "rename", moved);
        must(vault_list(s->v, moved, false, &l), "list", moved);
        if (l->len != 1)
            die("%s has %u items", moved, l->len);
        g_ptr_array_unref(l);
        expect(s->v, there, (guint64)n + 1);
        must(vault_unlink(s->v, there), "unlink", there);
        must(vault_rmdir(s->v, moved), "rmdir", moved);
    }
    g_atomic_int_add(&stress_running, -1);
    return NULL;
}

/* Looks at that folder all the time, which is what fills the caches. */
static gpointer stress_look(gpointer data)
{
    Stress *s = data;
    struct stat st;
    while (g_atomic_int_get(&stress_running) > 0)
        vault_stat(s->v, "/x/item 0", &st);
    return NULL;
}

static void stress(Vault *v, int steps)
{
    GThread *t[WRITERS + 1 + LOOKERS];
    Stress s[WRITERS + 1 + LOOKERS];
    g_atomic_int_set(&stress_running, WRITERS + 1);
    for (int i = 0; i < (int)G_N_ELEMENTS(t); i++) {
        s[i] = (Stress){v, i, steps};
        if (i < WRITERS) {
            g_autofree char *dir = g_strdup_printf("/s%d", i);
            must(vault_mkdir(v, dir, 0755), "mkdir", dir);
        }
        t[i] = g_thread_new(NULL, i < WRITERS ? stress_files : i == WRITERS ? stress_folders : stress_look, &s[i]);
    }
    for (int i = 0; i < (int)G_N_ELEMENTS(t); i++)
        g_thread_join(t[i]);
    remove_all(v, "/");
    printf("%d threads, %d rounds each\n", (int)G_N_ELEMENTS(t), steps);
}

/* ---- two threads after the same long name ----------------------------------- */

typedef struct {
    Vault *v;
    int    rounds, mode, side;
} Racer;
static gint race_gate;

static void race_meet(int n)
{
    g_atomic_int_inc(&race_gate);
    while (g_atomic_int_get(&race_gate) < 2 * n)
        ;
}

static void race_put(Vault *v, const char *path)
{
    VaultFile *f;
    if (!vault_file_open(v, path, O_RDWR | O_CREAT, 0644, &f))
        vault_file_close(f);
}

static gpointer racer(gpointer data)
{
    const Racer *r = data;
    for (int i = 0; i < r->rounds; i++) {
        g_autofree char *path = g_strdup_printf("/%d-%0200d", i, r->mode), *other = g_strdup_printf("/other-%d", i);
        if (r->side && r->mode)
            race_put(r->v, path);
        if (r->side && r->mode == 2)
            race_put(r->v, other);
        race_meet(2 * i + 1);
        if (!r->mode || (!r->side && r->mode == 1))
            race_put(r->v, path);
        else if (!r->side)
            vault_rename(r->v, other, path, 0);
        else
            vault_unlink(r->v, path);
        race_meet(2 * i + 2);
    }
    return NULL;
}

/* Creating against creating, against deleting, and renaming against deleting. */
static void race(Vault *v, int rounds)
{
    for (int mode = 0; mode < 3; mode++) {
        Racer a = {v, rounds, mode, 0}, b = {v, rounds, mode, 1};
        race_gate = 0;
        GThread *t = g_thread_new("a", racer, &a);
        racer(&b);
        g_thread_join(t);
        GPtrArray *l;
        struct stat st;
        int there = 0, listed = 0;
        for (int i = 0; i < rounds; i++) {
            g_autofree char *path = g_strdup_printf("/%d-%0200d", i, mode);
            there += !vault_stat(v, path, &st);
        }
        must(vault_list(v, "/", false, &l), "list", "/");
        for (guint i = 0; i < l->len; i++)
            listed += strlen(((VaultEntry *)l->pdata[i])->name) > 200;
        g_ptr_array_unref(l);
        printf("%d there, %d listed%s\n", there, listed, there == listed ? ", ok" : "");
        remove_all(v, "/");
    }
}

/* ---- file operations ------------------------------------------------------- */

static OpAnswer op_ask(Op *op, const OpConflict *c, bool *for_all, gpointer data)
{
    const char *a = data;
    printf("asked: %s%s%s\n", c->name, c->folders ? " (folders)" : "", c->can_replace ? "" : " (cannot replace)");
    *for_all = strstr(a, "-all") != NULL;
    if (c->folders && strstr(a, "+merge"))
        return OP_ANSWER_REPLACE;
    return g_str_has_prefix(a, "replace") ? OP_ANSWER_REPLACE : g_str_has_prefix(a, "both") ? OP_ANSWER_KEEP_BOTH : OP_ANSWER_SKIP;
}

static gint op_done;
static void op_finished(Op *op, gpointer data)
{
    g_atomic_int_set(&op_done, 1);
}

static int op_end(Op *op)
{
    OpProgress p;
    bool done;
    const gint64 begun = g_get_monotonic_time();
    double full = -1;
    do {
        done = g_atomic_int_get(&op_done);
        op_progress(op, &p);
        g_free(p.current);
        if (full < 0 && p.bytes_total && p.bytes_done >= p.bytes_total)
            full = (double)(g_get_monotonic_time() - begun) / 1e6;
        if (g_getenv("CANCEL_AT") && p.bytes_done > (guint64)atoll(g_getenv("CANCEL_AT")))
            op_cancel(op);
        if (g_getenv("CANCEL_LATE") && !p.counting && p.items_done == p.items_total)
            op_cancel(op);
        g_usleep(500);
    } while (!done);
    for (guint i = 0; i < op_errors(op)->len; i++)
        printf("error: %s\n", (char *)op_errors(op)->pdata[i]);
    printf("%u of %u items, %llu of %llu bytes%s, first at %s\n", op_items_done(op), p.items_total, (unsigned long long)p.bytes_done,
           (unsigned long long)p.bytes_total, op_cancelled(op) ? ", cancelled" : "", op_first_result(op) ? op_first_result(op) : "-");
    if (g_getenv("WATCH"))
        printf("100 %% after %.1f s, finished after %.1f s\n", full, (double)(g_get_monotonic_time() - begun) / 1e6);
    g_auto(GStrv) wiped = op_wiped(op);
    for (int i = 0; wiped[i]; i++)
        printf("wiped: %s\n", wiped[i]);
    return op_errors(op)->len ? 4 : 0;
}

/* ops VAULT copy|move|delete|check|import|export|import+wipe ANSWER DEST PATH...
 * With --to, the target is another vault. BETWEEN is a command to run before wiping. */
static int do_op(Vault *v, Vault *other, char **a)
{
    bool wipe = !strcmp(a[0], "import+wipe"), import = wipe || !strcmp(a[0], "import");
    OpKind kind = !strcmp(a[0], "move") ? OP_MOVE : !strcmp(a[0], "delete") ? OP_DELETE : !strcmp(a[0], "check") ? OP_CHECK : OP_COPY;
    OpCallbacks cb = {op_ask, op_finished, a[1]};
    Op *op = op_start(kind, import ? NULL : v, a + 3, !strcmp(a[0], "export") ? NULL : other ? other : v, a[2], NULL, &cb);
    int bad = op_end(op);
    GPtrArray *originals = wipe ? op_take_originals(op) : NULL;
    op_free(op);
    if (originals) {
        const char *between = g_getenv("BETWEEN");
        if (between && system(between))
            die("BETWEEN failed");
        g_atomic_int_set(&op_done, 0);
        op = op_start_wipe(originals, &cb);
        bad |= op_end(op);
        op_free(op);
    }
    return bad;
}

static Mount *mounted;

/* Changes behind the back of the mounted folder, as TuxFS's own window makes them. And "use":
 * whether programs have used what is in it, "inner": what a path leads to. */
static gpointer mount_commands(gpointer v)
{
    static const char *const uses[] = {"unused", "in use", "done"};
    char line[1000];
    ssize_t len;
    /* One line at a time. Not by stdio, whose lock would keep exit() waiting. */
    while ((len = read(0, line, sizeof line - 1)) > 0) {
        line[len] = 0;
        g_auto(GStrv) a = g_strsplit(g_strchomp(line), " ", 3);
        guint n = g_strv_length(a);
        if (n == 1 && !strcmp(a[0], "use")) {
            puts(uses[mount_use(mounted)]);
            fflush(stdout);
            continue;
        }
        if (n == 2 && !strcmp(a[0], "inner")) {
            g_autofree char *full = g_strconcat(mount_folder(mounted), a[1], NULL);
            g_autofree char *inner = mount_inner(mounted, full);
            puts(inner ? inner : "nothing");
            fflush(stdout);
            continue;
        }
        int r = n == 3 && !strcmp(a[0], "mv")      ? vault_rename(v, a[1], a[2], 0)
                : n == 3 && !strcmp(a[0], "store") ? vault_store(v, a[1], a[2], strlen(a[2]))
                : n == 2 && !strcmp(a[0], "rm")    ? vault_unlink(v, a[1])
                                                   : -EINVAL;
        puts(r ? g_strerror(-r) : "done");
        fflush(stdout);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    GError *e = NULL;
    VaultCreateOptions o = {0};
    gboolean ro = FALSE, times = FALSE, accept = FALSE, unbind = FALSE, older = FALSE;
    g_autofree char *type = NULL, *cipher = NULL, *state = NULL, *to = NULL;
    int seed = 1, steps = 1000;
    gboolean plain = FALSE, siv = FALSE, det = FALSE, fast = FALSE;
    GOptionEntry opts[] = {
        {"type", 0, 0, G_OPTION_ARG_STRING, &type, NULL, NULL}, {"cipher", 0, 0, G_OPTION_ARG_STRING, &cipher, NULL, NULL},
        {"plaintextnames", 0, 0, G_OPTION_ARG_NONE, &plain, NULL, NULL}, {"aessiv", 0, 0, G_OPTION_ARG_NONE, &siv, NULL, NULL},
        {"deterministic", 0, 0, G_OPTION_ARG_NONE, &det, NULL, NULL}, {"longnamemax", 0, 0, G_OPTION_ARG_INT, &o.long_name_max, NULL, NULL},
        {"logn", 0, 0, G_OPTION_ARG_INT, &o.scrypt_log_n, NULL, NULL}, {"fast", 0, 0, G_OPTION_ARG_NONE, &fast, NULL, NULL},
        {"blocksize", 0, 0, G_OPTION_ARG_INT, &o.block_size, NULL, NULL},
        {"state", 0, 0, G_OPTION_ARG_STRING, &state, NULL, NULL}, {"ro", 0, 0, G_OPTION_ARG_NONE, &ro, NULL, NULL},
        {"times", 0, 0, G_OPTION_ARG_NONE, &times, NULL, NULL}, {"seed", 0, 0, G_OPTION_ARG_INT, &seed, NULL, NULL},
        {"steps", 0, 0, G_OPTION_ARG_INT, &steps, NULL, NULL}, {"accept-replaced", 0, 0, G_OPTION_ARG_NONE, &accept, NULL, NULL},
        {"to", 0, 0, G_OPTION_ARG_STRING, &to, NULL, NULL}, {"accept-older", 0, 0, G_OPTION_ARG_NONE, &older, NULL, NULL}, {"unbind", 0, 0, G_OPTION_ARG_NONE, &unbind, NULL, NULL}, {NULL}};
    GOptionContext *ctx = g_option_context_new("COMMAND VAULT [ARGS]");
    g_option_context_add_main_entries(ctx, opts, NULL);
    if (!g_option_context_parse(ctx, &argc, &argv, &e) || argc < 3)
        die("%s", e ? e->message : "usage: vaulttool COMMAND VAULT [ARGS]");
    g_option_context_free(ctx);
    const char *cmd = argv[1], *dir = argv[2];
    const char *pass = g_getenv("PASS") ?: "test";
    VaultSecret secret = {.password = pass};
    umask(0);
    if (!state)
        state = g_build_filename(g_get_tmp_dir(), "vaulttool-state", NULL);
    state_dir = state;
    open_flags = (ro ? VAULT_OPEN_READ_ONLY : 0) | (accept ? VAULT_OPEN_ACCEPT_REPLACED : 0) | (unbind ? VAULT_OPEN_UNBIND_CLIENT : 0) |
                 (older ? VAULT_OPEN_ACCEPT_OLDER : 0);

    if (!strcmp(cmd, "create")) {
        o.type = type && !g_ascii_strcasecmp(type, "cryfs") ? VAULT_CRYFS : VAULT_GOCRYPTFS;
        o.cipher = cipher;
        o.plaintext_names = plain;
        o.aes_siv = siv;
        o.deterministic_names = det;
        o.fast_kdf = fast;
        if (!vault_create(dir, &o, pass, NULL, &e))
            die("create: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "passwd")) {
        if (!vault_change_password(dir, &secret, argv[3], NULL, &e))
            die("passwd: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "pack")) {        /* DIR FILE [PERCENT] */
        if (!pack_create(dir, argv[3], vault_path_name(dir), argc > 4 ? atoi(argv[4]) : 0, NULL, NULL,
                         NULL, &e))
            die("pack: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "unpack") || !strcmp(cmd, "unpack-config")) {      /* FILE DIR */
        PackFound f = {0};
        bool ok = strcmp(cmd, "unpack") ? pack_extract_config(dir, argv[3], &e) : pack_extract(dir, argv[3], NULL, &f, &e);
        const RepairReport *r = f.repair;
        if (r)
            printf("damaged %u, fixed %u, hopeless %u, bad volumes %u\n", r->damaged, r->fixed, r->hopeless, r->bad_volumes);
        if (f.damaged)
            puts("incomplete");
        pack_found_clear(&f);
        if (!ok)
            die("unpack: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "pack-repair")) {  /* FILE PERCENT */
        if (!pack_set_repair(dir, atoi(argv[3]), NULL, &e))
            die("pack-repair: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "pack-info")) {
        printf("%s %d\n", vault_type_name(pack_detect(dir)), pack_repair_percent(dir));
        return 0;
    }
    if (!strcmp(cmd, "repair-update")) {
        if (!repair_update(dir, argc > 3 ? atoi(argv[3]) : 10, NULL, &e))
            die("repair-update: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "repair") || !strcmp(cmd, "repair-file") || !strcmp(cmd, "repair-append")) {
        int mode = 0;       /* of: fix, back */
        RepairReport *r;
        for (int i = 3; i < argc; i++)
            mode |= !strcmp(argv[i], "fix") ? REPAIR_FIX : !strcmp(argv[i], "back") ? REPAIR_BRING_BACK
                    : !strcmp(argv[i], "doubt") ? REPAIR_DOUBTFUL : 0;
        const Progress meanwhile = {ignore_total, run_meanwhile, NULL};
        if (strcmp(cmd, "repair")) {
            int fd = open(dir, O_RDWR);
            if (!strcmp(cmd, "repair-append")) {
                if (!repair_append(fd, argc > 3 ? atoi(argv[3]) : 10, NULL, &e))
                    die("repair-append: %s", e->message);
                return 0;
            }
            r = repair_run_file(fd, mode, NULL, &e);
        } else
            r = repair_run(dir, mode, &meanwhile, &e);
        if (!r)
            die("repair: %s", e->message);
        printf("%u files, %u damaged, %u missing, %u fixed, %u hopeless, %u changed, %u added, %u bad volumes",
               r->files, r->damaged, r->missing, r->fixed, r->hopeless, r->changed, r->added, r->bad_volumes);
        if (r->doubtful)
            printf(", %u doubtful", r->doubtful);
        puts("");
        for (guint i = 0; g_getenv("NAMES") && i < r->names->len; i++)
            puts(r->names->pdata[i]);
        int left = r->hopeless || r->damaged + r->missing != r->fixed;
        repair_report_free(r);
        return left ? 3 : 0;
    }
    if (!strcmp(cmd, "recovery-key")) {
        char *k = vault_recovery_key(dir, &secret, &e);
        if (!k)
            die("recovery-key: %s", e->message);
        puts(k);
        return 0;
    }
    if (!strcmp(cmd, "reset")) {
        if (!vault_reset_password(dir, argv[3], argv[4], &e))
            die("reset: %s", e->message);
        return 0;
    }
    if (!strcmp(cmd, "derive-key")) {
        VaultKey k;
        Vault *v = vault_open(dir, &secret, 0, state_dir, &k, &e);
        if (!v)
            die("open: %s", e->message);
        puts(hex_encode(k.data, k.len, false));
        vault_key_clear(&k);
        vault_unref(v);
        return 0;
    }

    Vault *v = open_vault(dir);
    int result = 0;
    if (!strcmp(cmd, "ops")) {
        Vault *other = to ? open_vault(to) : NULL;
        result = do_op(v, other, argv + 3);
        if (other) {
            int r = vault_lock(other);
            if (r)
                printf("locking %s: %s\n", to, g_strerror(-r));
            vault_unref(other);
        }
    } else if (!strcmp(cmd, "tree")) {
        tree(v, argc > 3 ? argv[3] : "/", times);
    } else if (!strcmp(cmd, "import")) {
        import(v, argv[3], argc > 4 ? argv[4] : "/");
    } else if (!strcmp(cmd, "clear")) {
        remove_all(v, "/");
    } else if (!strcmp(cmd, "cat")) {
        GBytes *b;
        must(vault_load(v, argv[3], 0, &b), "load", argv[3]);
        fwrite(g_bytes_get_data(b, NULL), 1, g_bytes_get_size(b), stdout);
        g_bytes_unref(b);
    } else if (!strcmp(cmd, "store")) {
        must(vault_store(v, argv[3], argv[4], strlen(argv[4])), "store", argv[3]);
    } else if (!strcmp(cmd, "chmod")) {     /* VAULT MODE PATH */
        must(vault_chmod(v, argv[4], (mode_t)strtol(argv[3], NULL, 8)), "chmod", argv[4]);
    } else if (!strcmp(cmd, "race")) {
        race(v, atoi(argv[3]));
    } else if (!strcmp(cmd, "unlink-open")) {   /* then locked, before it is closed */
        VaultFile *f;
        must(vault_file_open(v, argv[3], O_RDONLY, 0, &f), "open", argv[3]);
        must(vault_unlink(v, argv[3]), "unlink", argv[3]);
        must(vault_lock(v), "lock", "");
        vault_file_close(f);
        vault_unref(v);
        return 0;
    } else if (!strcmp(cmd, "hold")) {      /* until its input ends */
        puts("ready");
        fflush(stdout);
        while (getchar() != EOF)
            ;
    } else if (!strcmp(cmd, "churn")) {
        churn(v, (guint32)seed);
    } else if (!strcmp(cmd, "mount")) {     /* until SIGTERM; with FILES, only these of the folder IN */
        sigset_t set;
        int sig;
        sigemptyset(&set);
        sigaddset(&set, SIGTERM);
        sigaddset(&set, SIGINT);
        pthread_sigmask(SIG_BLOCK, &set, NULL);
        g_auto(GStrv) files = g_getenv("FILES") ? g_strsplit(g_getenv("FILES"), "\n", 0) : NULL;
        Mount *m = files ? mount_files(v, g_getenv("IN"), files, argv[3], "test files", NULL, NULL, &e)
                         : mount_new(v, argv[3], "test vault", NULL, NULL, &e);
        mounted = m;
        if (!m)
            die("mount: %s", e->message);
        puts("ready");
        fflush(stdout);
        if (g_getenv("COMMANDS"))
            g_thread_unref(g_thread_new("commands", mount_commands, v));
        sigwait(&set, &sig);
        if (!mount_free(m, false, &e)) {
            g_auto(GStrv) users = mount_users(m);
            g_autofree char *list = g_strjoinv(", ", users);
            printf("unmount: %s Used by: %s\n", e->message, list);
            g_clear_error(&e);
            if (!mount_free(m, true, &e))
                die("forced unmount: %s", e->message);
        }
    } else if (!strcmp(cmd, "verify")) {
        verify(v);
    } else if (!strcmp(cmd, "stress")) {
        stress(v, steps);
    } else if (!strcmp(cmd, "fuzz")) {
        model = argv[3];
        fuzz(&v, dir, (guint32)seed, steps);
    } else {
        die("unknown command %s", cmd);
    }
    if (vault_damage_count(v) > (guint)torn) {
        g_autofree char *last = vault_last_damage(v);
        fprintf(stderr, "damage: %u, last: %s\n", vault_damage_count(v), last);
    }
    int bad = result ? result : vault_damage_count(v) > (guint)torn ? 3 : 0;
    must(vault_lock(v), "lock", dir);
    vault_unref(v);
    return bad;
}
