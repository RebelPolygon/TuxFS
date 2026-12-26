/* TuxFS - getting files onto the drive while they are being written.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#define _GNU_SOURCE
#include "drive.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <unistd.h>

#define LEAST   (4u << 20)      /* bytes at a time */
#define MOST    (512u << 20)

struct Drive {
    int      fd;
    GThread *thread;            /* once there is enough for it to do */
    GMutex   lock;              /* protects the rest */
    GCond    moved;
    guint64  written, safe;     /* bytes since drive_open() */
    guint64  portion;           /* what the drive takes in half a second */
    bool     ends;
    int      error;             /* the system tells each one only once */
};

Drive *drive_open(const char *path)
{
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1;
    if (fd < 0)
        return NULL;
    Drive *d = g_new0(Drive, 1);
    d->fd = fd;
    d->portion = LEAST;
    g_mutex_init(&d->lock);
    g_cond_init(&d->moved);
    return d;
}

/* The lock is held before and after. */
static void flush(Drive *d)
{
    const guint64 upto = d->written, n = upto - d->safe;
    const gint64 begun = g_get_monotonic_time();
    g_mutex_unlock(&d->lock);
    const int r = syncfs(d->fd) ? -errno : 0;
    const gint64 took = MAX(g_get_monotonic_time() - begun, 1000);
    g_mutex_lock(&d->lock);
    d->safe = MAX(d->safe, upto);
    d->error = d->error ? d->error : r;
    d->portion = CLAMP(n * (G_USEC_PER_SEC / 2) / (guint64)took, MAX(LEAST, d->portion / 2),
                       MIN(MOST, d->portion * 2));
    g_cond_broadcast(&d->moved);
}

static gpointer run(gpointer data)
{
    Drive *d = data;
    g_mutex_lock(&d->lock);
    while (!d->ends) {
        if (d->written - d->safe >= d->portion)
            flush(d);
        else
            g_cond_wait(&d->moved, &d->lock);
    }
    g_mutex_unlock(&d->lock);
    return NULL;
}

void drive_wrote(Drive *d, guint64 bytes)
{
    if (!d)
        return;
    g_mutex_lock(&d->lock);
    d->written += bytes;
    if (d->written - d->safe >= d->portion) {
        if (!d->thread)
            d->thread = g_thread_new("drive", run, d);
        g_cond_broadcast(&d->moved);
    }
    while (d->written - d->safe > 2 * d->portion)
        g_cond_wait(&d->moved, &d->lock);
    g_mutex_unlock(&d->lock);
}

static void stop(Drive *d)
{
    g_mutex_lock(&d->lock);
    d->ends = true;
    g_cond_broadcast(&d->moved);
    g_mutex_unlock(&d->lock);
    if (d->thread)
        g_thread_join(g_steal_pointer(&d->thread));
    d->ends = false;
}

int drive_finish(Drive *d)
{
    if (!d)
        return 0;
    stop(d);                    /* so that no error goes to the thread instead */
    g_mutex_lock(&d->lock);
    flush(d);
    const int r = d->error;
    g_mutex_unlock(&d->lock);
    return r;
}

void drive_close(Drive *d)
{
    if (!d)
        return;
    stop(d);
    close(d->fd);
    g_mutex_clear(&d->lock);
    g_cond_clear(&d->moved);
    g_free(d);
}
