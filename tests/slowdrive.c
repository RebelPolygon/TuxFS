/* TuxFS - a slow drive, to be preloaded into a test program. As with a real one, writing takes no
 * time at first, as the system keeps it in memory. Only waiting for the drive takes as long as it
 * needs for what was written since.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * DRIVE: the folder where it is mounted, so to speak. MBS: megabytes that it writes in a second.
 * LOG: gets a line for each time that somebody waited, with the megabytes. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#define NEXT(name)                                                             \
    static __typeof__(name) *next;                                             \
    if (!next)                                                                 \
        next = (__typeof__(next))dlsym(RTLD_NEXT, #name)

static pthread_mutex_t busy = PTHREAD_MUTEX_INITIALIZER;
static long waiting;            /* bytes that are only in memory */

static int is_there(int fd)
{
    const char *drive = getenv("DRIVE");
    char link[40], path[PATH_MAX];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    const ssize_t n = drive ? readlink(link, path, sizeof path) : -1;
    return n >= (ssize_t)strlen(drive ? drive : "") && !strncmp(path, drive, strlen(drive));
}

static ssize_t wrote(int fd, ssize_t n)
{
    if (n > 0 && is_there(fd))
        __atomic_add_fetch(&waiting, n, __ATOMIC_RELAXED);
    return n;
}

static int wait_for(int fd, int r)
{
    if (!is_there(fd))
        return r;
    pthread_mutex_lock(&busy);
    const long n = __atomic_exchange_n(&waiting, 0, __ATOMIC_RELAXED);
    const char *log = getenv("LOG"), *mbs = getenv("MBS");
    const double s = (double)n / 1e6 / (mbs ? atof(mbs) : 30);
    const struct timespec t = {(time_t)s, (long)((s - (double)(time_t)s) * 1e9)};
    FILE *f = log && n ? fopen(log, "a") : NULL;
    if (f) {
        fprintf(f, "%.1f\n", (double)n / 1e6);
        fclose(f);
    }
    nanosleep(&t, NULL);
    pthread_mutex_unlock(&busy);
    return r;
}

ssize_t write(int fd, const void *buf, size_t n)
{
    NEXT(write);
    return n < 512 ? next(fd, buf, n) : wrote(fd, next(fd, buf, n));
}

ssize_t writev(int fd, const struct iovec *v, int n)
{
    NEXT(writev);
    return wrote(fd, next(fd, v, n));
}

ssize_t pwrite(int fd, const void *buf, size_t n, off_t off)
{
    NEXT(pwrite);
    return wrote(fd, next(fd, buf, n, off));
}

ssize_t pwritev(int fd, const struct iovec *v, int n, off_t off)
{
    NEXT(pwritev);
    return wrote(fd, next(fd, v, n, off));
}

#ifdef __GLIBC__        /* where these are more than other names for the same */
ssize_t pwrite64(int fd, const void *buf, size_t n, off64_t off)
{
    NEXT(pwrite64);
    return wrote(fd, next(fd, buf, n, off));
}

ssize_t pwritev64(int fd, const struct iovec *v, int n, off64_t off)
{
    NEXT(pwritev64);
    return wrote(fd, next(fd, v, n, off));
}
#endif

int fsync(int fd)
{
    NEXT(fsync);
    return wait_for(fd, next(fd));
}

int fdatasync(int fd)
{
    NEXT(fdatasync);
    return wait_for(fd, next(fd));
}

int syncfs(int fd)
{
    NEXT(syncfs);
    return wait_for(fd, next(fd));
}
