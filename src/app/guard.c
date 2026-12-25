/* TuxFS - locks vaults when nobody is looking.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * DroidFS locks when the app goes to the background or the screen turns off.
 * Here the signs are: the screen gets locked, the computer goes to sleep, or a
 * vault has not been used for a while. */
#include <gio/gunixfdlist.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "front.h"

static gint64 last_input;
/* Why everything should be locked, as nobody is there. Holds on until the user is back,
 * as a vault may be in use at first. */
static const char *away;
static guint away_timer;
static GDBusConnection *system_bus;
static int sleep_lock = -1;         /* delays suspending until we are done */

typedef struct {
    const char *why;
    char       *kept;               /* names of texts that were not saved */
    bool        stopped;            /* an operation that waited for an answer */
} Locking;

void guard_activity(void)
{
    last_input = g_get_monotonic_time();
}

/* Once for each time: it is tried again and again. */
static G_GNUC_PRINTF(2, 3) void still_open(TfVault *tv, const char *fmt, ...)
{
    if (tv->told)
        return;
    tv->told = true;
    va_list ap;
    va_start(ap, fmt);
    g_autofree char *why = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *body = g_strconcat(
        why, away ? " It will be locked as soon as that is possible." : "", NULL);
    g_autoptr(GNotification) n = note_new("Vault not locked");
    g_notification_set_body(n, body);
    g_application_send_notification(g_application_get_default(), tv->id, n);
}

static void locked(TfVault *tv, GError *error, gpointer data)
{
    Locking *l = data;
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_BUSY) && tv->mount) {
        /* Pulling the folder away could destroy somebody's unsaved work. */
        if (!tv->told) {
            g_auto(GStrv) users = mount_users(tv->mount);
            g_autofree char *names = g_strjoinv(", ", users);
            still_open(tv, "“%s” is still open because %s uses its folder.", tv->name,
                       *names ? names : "another program");
        }
    } else if (g_error_matches(error, VAULT_ERROR, VAULT_ERROR_UNWRITTEN)) {
        still_open(tv, "“%s” is still open because the last changes to it could not be "
                       "written: %s.", tv->name, error->message);
    } else {
        if (tv->told)
            g_application_withdraw_notification(g_application_get_default(), tv->id);
        tv->told = false;
        g_autoptr(GString) s = g_string_new(error ? error->message : NULL);
        if (l->kept)
            g_string_append_printf(s, "%sWhat you wrote was not saved. It is in the vault as "
                                   "%s, next to the original.", s->len ? "\n\n" : "", l->kept);
        if (l->stopped)
            g_string_append_printf(s, "%sFiles were being processed, but that had stopped at "
                                   "a question, so not everything was done.",
                                   s->len ? "\n\n" : "");
        if (s->len) {
            g_autofree char *title = g_strdup_printf("“%s” was locked", tv->name);
            tell(title, s->str);
        } else {
            toast("“%s” was locked: %s", tv->name, l->why);
        }
    }
    g_free(l->kept);
    g_free(l);
}

static void lock_vault(TfVault *tv, const char *why)
{
    bool work = activity_running(tv);
    g_autofree char *kept = NULL;
    if (!tv->vault || tv->busy)
        return;
    /* An operation that has a question gets no answer, as nobody is there. */
    if (work && !activity_waits(tv)) {
        still_open(tv, "Files in “%s” are still being processed.", tv->name);
        return;
    }
    if (!front_rescue(tv, &kept)) {
        still_open(tv, "“%s” is still open because a text in it is not saved, and no copy of "
                       "it could be stored.", tv->name);
        return;
    }
    Locking *l = g_new(Locking, 1);
    *l = (Locking){why, g_steal_pointer(&kept), work};
    tf_vault_lock(tv, 0, locked, l);
}

static gboolean check(gpointer data)
{
    const gint64 limit = settings.idle_minutes * 60 * G_USEC_PER_SEC;
    const gint64 now = g_get_monotonic_time();
    guint open = 0;
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (!tv->vault)
            continue;
        open++;
        if (away)
            lock_vault(tv, away);
        else if (limit && now - last_input >= limit && now - tv->since >= limit &&
                 now - vault_last_use(tv->vault) >= limit)
            lock_vault(tv, "it was not used for a while");
        else
            tv->told = false;
    }
    if (!data)
        return G_SOURCE_CONTINUE;
    if (away && open)               /* the timer for when the user is away */
        return G_SOURCE_CONTINUE;
    away_timer = 0;
    return G_SOURCE_REMOVE;
}

static void user_left(const char *why)
{
    away = why;
    if (!away_timer)
        away_timer = g_timeout_add_seconds(3, check, &away_timer);
    check(NULL);
}

static void user_back(void)
{
    away = NULL;
}

/* In the window: this can only be somebody who is here. */
void guard_input(void)
{
    guard_activity();
    user_back();
}

void guard_end(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        g_autofree char *kept = NULL;
        if (tv->vault)
            front_rescue(tv, &kept);
    }
    vaults_lock_all_now();
}

/* ---- screen lock ------------------------------------------------------------------ */

/* GNOME, KDE, Cinnamon, MATE and Xfce each have a name of their own for the same
 * interface: org.*.ScreenSaver with a signal ActiveChanged(b). */
static void screen_saver(GDBusConnection *c, const char *sender,
                         const char *path, const char *iface,
                         const char *signal, GVariant *args, gpointer data)
{
    gboolean active = FALSE;
    if (!g_str_has_suffix(iface, "ScreenSaver") ||
        !g_variant_is_of_type(args, G_VARIANT_TYPE("(b)")))
        return;
    g_variant_get(args, "(b)", &active);
    if (!active)
        user_back();
    else if (settings.lock_on_screen_lock)
        user_left("the screen was locked");
}

static void got_session_user(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GVariant) r =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
    g_autoptr(GVariant) user = NULL;
    guint32 uid = getuid();
    if (r)
        g_variant_get(r, "(v)", &user);
    if (user && g_variant_is_of_type(user, G_VARIANT_TYPE("(uo)")))
        g_variant_get(user, "(uo)", &uid, NULL);
    if (uid == getuid() && settings.lock_on_screen_lock)
        user_left("the screen was locked");
}

/* "loginctl lock-session", which small desktops use. Which session this program
 * belongs to is hard to tell, as many desktops start programs outside of any. So
 * every one of this user's sessions counts. */
static void session_lock(GDBusConnection *c, const char *sender,
                         const char *path, const char *iface,
                         const char *signal, GVariant *args, gpointer data)
{
    g_dbus_connection_call(c, "org.freedesktop.login1", path,
                           "org.freedesktop.DBus.Properties", "Get",
                           g_variant_new("(ss)", iface, "User"),
                           G_VARIANT_TYPE("(v)"), 0, 1000, NULL, got_session_user,
                           NULL);
}

static void session_unlock(GDBusConnection *c, const char *sender,
                           const char *path, const char *iface,
                           const char *signal, GVariant *args, gpointer data)
{
    user_back();
}

/* ---- suspend and shutdown ------------------------------------------------------------ */

static void got_sleep_lock(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GUnixFDList) fds = NULL;
    g_autoptr(GVariant) r = g_dbus_connection_call_with_unix_fd_list_finish(
        G_DBUS_CONNECTION(src), &fds, res, NULL);
    if (r && fds && sleep_lock < 0)
        sleep_lock = g_unix_fd_list_get(fds, 0, NULL);
}

static void take_sleep_lock(void)
{
    if (sleep_lock < 0)
        g_dbus_connection_call_with_unix_fd_list(
            system_bus, "org.freedesktop.login1", "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager", "Inhibit",
            g_variant_new("(ssss)", "sleep:shutdown", "TuxFS", "Locking vaults", "delay"),
            G_VARIANT_TYPE("(h)"), 0, 2000, NULL, NULL, got_sleep_lock, NULL);
}

static gboolean release_sleep_lock(gpointer data)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (tv->busy)
            return G_SOURCE_CONTINUE;
    }
    if (sleep_lock >= 0)
        close(sleep_lock);
    sleep_lock = -1;
    return G_SOURCE_REMOVE;
}

static void prepare_for_sleep(GDBusConnection *c, const char *sender,
                              const char *path, const char *iface,
                              const char *signal, GVariant *args, gpointer data)
{
    gboolean going = FALSE;
    if (!g_variant_is_of_type(args, G_VARIANT_TYPE("(b)")))
        return;
    g_variant_get(args, "(b)", &going);
    if (!going) {
        take_sleep_lock();
        return;
    }
    if (settings.lock_on_suspend)
        user_left("the computer went to sleep");
    g_timeout_add(50, release_sleep_lock, NULL);
}

/* The computer goes off in some seconds: what is in memory has to be written. */
static void prepare_for_shutdown(GDBusConnection *c, const char *sender,
                                 const char *path, const char *iface,
                                 const char *signal, GVariant *args, gpointer data)
{
    gboolean going = FALSE;
    if (g_variant_is_of_type(args, G_VARIANT_TYPE("(b)")))
        g_variant_get(args, "(b)", &going);
    if (going)
        front_end();
}

static void got_system_bus(GObject *src, GAsyncResult *res, gpointer data)
{
    system_bus = g_bus_get_finish(res, NULL);
    if (!system_bus)
        return;
    g_dbus_connection_signal_subscribe(
        system_bus, "org.freedesktop.login1", "org.freedesktop.login1.Manager",
        "PrepareForSleep", "/org/freedesktop/login1", NULL, 0, prepare_for_sleep,
        NULL, NULL);
    g_dbus_connection_signal_subscribe(
        system_bus, "org.freedesktop.login1", "org.freedesktop.login1.Manager",
        "PrepareForShutdown", "/org/freedesktop/login1", NULL, 0,
        prepare_for_shutdown, NULL, NULL);
    g_dbus_connection_signal_subscribe(
        system_bus, "org.freedesktop.login1", "org.freedesktop.login1.Session",
        "Lock", NULL, NULL, 0, session_lock, NULL, NULL);
    g_dbus_connection_signal_subscribe(
        system_bus, "org.freedesktop.login1", "org.freedesktop.login1.Session",
        "Unlock", NULL, NULL, 0, session_unlock, NULL, NULL);
    take_sleep_lock();
}

static void got_session_bus(GObject *src, GAsyncResult *res, gpointer data)
{
    GDBusConnection *bus = g_bus_get_finish(res, NULL);
    if (bus)
        g_dbus_connection_signal_subscribe(bus, NULL, NULL, "ActiveChanged",
                                           NULL, NULL, 0, screen_saver, NULL,
                                           NULL);
}

void guard_init(void)
{
    guard_activity();
    g_timeout_add_seconds(10, check, NULL);
    g_bus_get(G_BUS_TYPE_SYSTEM, NULL, got_system_bus, NULL);
    g_bus_get(G_BUS_TYPE_SESSION, NULL, got_session_bus, NULL);
}
