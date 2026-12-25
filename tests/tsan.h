/* TuxFS - tells ThreadSanitizer about GLib's locks, which it cannot see since
 * GLib itself is not instrumented. Included before everything by "make tsan".
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include <gio/gio.h>
#include <sanitizer/tsan_interface.h>

#pragma GCC diagnostic ignored "-Wunused-function"

static inline void ts_mutex_lock(GMutex *m)
{
    __tsan_mutex_pre_lock(m, 0);
    g_mutex_lock(m);
    __tsan_mutex_post_lock(m, 0, 0);
}
static inline void ts_mutex_unlock(GMutex *m)
{
    __tsan_mutex_pre_unlock(m, 0);
    g_mutex_unlock(m);
    __tsan_mutex_post_unlock(m, 0);
}
static inline void ts_mutex_clear(GMutex *m)
{
    __tsan_mutex_destroy(m, 0);
    g_mutex_clear(m);
}
static inline void ts_rw_writer_lock(GRWLock *l)
{
    __tsan_mutex_pre_lock(l, 0);
    g_rw_lock_writer_lock(l);
    __tsan_mutex_post_lock(l, 0, 0);
}
static inline void ts_rw_writer_unlock(GRWLock *l)
{
    __tsan_mutex_pre_unlock(l, 0);
    g_rw_lock_writer_unlock(l);
    __tsan_mutex_post_unlock(l, 0);
}
static inline void ts_rw_reader_lock(GRWLock *l)
{
    __tsan_mutex_pre_lock(l, __tsan_mutex_read_lock);
    g_rw_lock_reader_lock(l);
    __tsan_mutex_post_lock(l, __tsan_mutex_read_lock, 0);
}
static inline void ts_rw_reader_unlock(GRWLock *l)
{
    __tsan_mutex_pre_unlock(l, __tsan_mutex_read_lock);
    g_rw_lock_reader_unlock(l);
    __tsan_mutex_post_unlock(l, __tsan_mutex_read_lock);
}
static inline void ts_rw_clear(GRWLock *l)
{
    __tsan_mutex_destroy(l, 0);
    g_rw_lock_clear(l);
}
static inline void ts_cond_wait(GCond *c, GMutex *m)
{
    __tsan_mutex_pre_unlock(m, 0);
    __tsan_mutex_post_unlock(m, 0);
    g_cond_wait(c, m);
    __tsan_mutex_pre_lock(m, 0);
    __tsan_mutex_post_lock(m, 0, 0);
}
static inline gboolean ts_cond_wait_until(GCond *c, GMutex *m, gint64 end)
{
    __tsan_mutex_pre_unlock(m, 0);
    __tsan_mutex_post_unlock(m, 0);
    gboolean r = g_cond_wait_until(c, m, end);
    __tsan_mutex_pre_lock(m, 0);
    __tsan_mutex_post_lock(m, 0, 0);
    return r;
}
/* What is handed to a thread pool; there is one pool per source file. */
static GFunc ts_pool_func;
static char ts_pool_sync;
static void ts_pool_run(gpointer data, gpointer user)
{
    __tsan_acquire(&ts_pool_sync);
    ts_pool_func(data, user);
    __tsan_release(&ts_pool_sync);
}
static inline GThreadPool *ts_pool_new(GFunc f, gpointer user, gint max,
                                       gboolean exclusive, GError **e)
{
    ts_pool_func = f;
    return g_thread_pool_new(ts_pool_run, user, max, exclusive, e);
}
static inline gboolean ts_pool_push(GThreadPool *p, gpointer data, GError **e)
{
    __tsan_release(&ts_pool_sync);
    return g_thread_pool_push(p, data, e);
}
static inline gboolean ts_once_enter(volatile void *at, gboolean first)
{
    __tsan_acquire((void *)at);
    return first;
}

#define g_mutex_lock             ts_mutex_lock
#define g_mutex_unlock           ts_mutex_unlock
#define g_mutex_clear            ts_mutex_clear
#define g_rw_lock_writer_lock    ts_rw_writer_lock
#define g_rw_lock_writer_unlock  ts_rw_writer_unlock
#define g_rw_lock_reader_lock    ts_rw_reader_lock
#define g_rw_lock_reader_unlock  ts_rw_reader_unlock
#define g_rw_lock_clear          ts_rw_clear
#define g_cond_wait              ts_cond_wait
#define g_cond_wait_until        ts_cond_wait_until
#define g_thread_pool_new        ts_pool_new
#define g_thread_pool_push       ts_pool_push
#undef g_once_init_enter
#undef g_once_init_leave
#define g_once_init_enter(at)    ts_once_enter(at, (g_once_init_enter)(at))
#define g_once_init_leave(at, v) \
    (__tsan_release((void *)(at)), (g_once_init_leave)((at), (gsize)(v)))
