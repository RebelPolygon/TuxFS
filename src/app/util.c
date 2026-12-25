/* TuxFS - small helpers: work in the background, short messages, sizes, times, names.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "app.h"
#include "front.h"

/* ---- background work --------------------------------------------------------------- */

typedef struct {
    AsyncFunc work, done;
    gpointer  data;
} Async;

static void async_work(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
    ((Async *)data)->work(((Async *)data)->data);
    g_task_return_boolean(t, TRUE);
}

static void async_done(GObject *src, GAsyncResult *res, gpointer data)
{
    Async *a = data;
    a->done(a->data);
    g_free(a);
}

/* A plain GTask may free its data in the thread, as that can hold on to the task
 * for longer than we do. */
void run_async(AsyncFunc work, AsyncFunc done, gpointer data)
{
    Async *a = g_new(Async, 1);
    *a = (Async){work, done, data};
    GTask *t = g_task_new(NULL, NULL, async_done, a);
    g_task_set_task_data(t, a, NULL);
    g_task_run_in_thread(t, async_work);
    g_object_unref(t);
}

void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    g_autofree char *text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    if (!background_is_on()) {
        front_toast(text);
        return;
    }
    g_autoptr(GNotification) n = note_new(text);
    g_application_send_notification(g_application_get_default(), NULL, n);
}

GNotification *note_new(const char *title)
{
    g_autoptr(GIcon) icon = g_themed_icon_new(app_icon());
    GNotification *n = g_notification_new(title);
    g_notification_set_icon(n, icon);
    g_notification_set_default_action(n, "app.show");
    return n;
}

void tell(const char *title, const char *body)
{
    Question q = {.title = title, .body = body, .labels = {"OK"}};
    front_ask(&q, NULL, NULL);
}

/* ---- text ----------------------------------------------------------------------- */

const char *format_items(guint n, char buf[32])
{
    g_snprintf(buf, 32, "%u item%s", n, n == 1 ? "" : "s");
    return buf;
}

char *format_size(guint64 bytes)
{
    return g_format_size(bytes);
}

char *format_time(gint64 t)
{
    g_autoptr(GDateTime) then = g_date_time_new_from_unix_local(t);
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    if (!then)
        return g_strdup("");
    g_autoptr(GDateTime) midnight = g_date_time_new_local(
        g_date_time_get_year(now), g_date_time_get_month(now),
        g_date_time_get_day_of_month(now), 0, 0, 0);
    GTimeSpan ago = g_date_time_difference(midnight, then);
    if (g_date_time_compare(then, now) <= 0 && ago <= 0)
        return g_date_time_format(then, "Today, %H:%M");
    if (ago > 0 && ago <= G_TIME_SPAN_DAY)
        return g_date_time_format(then, "Yesterday, %H:%M");
    if (g_date_time_get_year(then) == g_date_time_get_year(now))
        return g_date_time_format(then, "%-d %B, %H:%M");
    return g_date_time_format(then, "%-d %B %Y");
}

const char *error_text(int error)
{
    return error == -EIO ? "The data is damaged" : g_strerror(-error);
}

const char *error_advice(int error)
{
    return error == -EIO
        ? "The data is damaged. If this vault has repair data, lock the vault and "
          "choose “Repair data…” in its menu."
        : g_strerror(-error);
}

char *display_name(const char *raw)
{
    return g_utf8_make_valid(raw, -1);
}

char *home_relative(const char *path)
{
    const char *home = g_get_home_dir();
    size_t n = strlen(home);
    g_autofree char *shown =
        !strncmp(path, home, n) && (path[n] == '/' || !path[n])
            ? g_strconcat("~", path + n, NULL) : g_strdup(path);
    return display_name(shown);
}

/* ---- the system ---------------------------------------------------------------------- */

const char *by_system(const char *debian, const char *fedora, const char *arch,
                      const char *other)
{
    g_autofree char *id = g_get_os_info(G_OS_INFO_KEY_ID), *like = g_get_os_info("ID_LIKE");
    g_autofree char *all = g_strdup_printf(" %s %s ", id ? id : "", like ? like : "");
    return strstr(all, " debian ") || strstr(all, " ubuntu ") ? debian
           : strstr(all, " fedora ") || strstr(all, " rhel ") ? fedora
           : strstr(all, " arch ")                            ? arch
                                                              : other;
}
