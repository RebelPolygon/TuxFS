/* TuxFS - going on without a window, while a vault is mounted.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "app.h"
#include "front.h"

#define NOTE "background"

static bool hidden;
static guint timer;
static char *noted;                 /* the vaults the notification is about */

bool background_is_on(void)
{
    return hidden;
}

static void show_note(const char *names, bool quietly)
{
    if (!g_strcmp0(names, noted))
        return;
    g_free(noted);
    noted = g_strdup(names);
    g_autoptr(GNotification) n = note_new("Vaults stay available");
    g_autofree char *body = g_strdup_printf(
        "Other programs can still use files of %s. Lock when you are done.", names);
    g_notification_set_body(n, body);
    g_notification_add_button(n, "Lock and quit", "app.quit");
    if (quietly)
        g_notification_set_priority(n, G_NOTIFICATION_PRIORITY_LOW);
    g_application_send_notification(g_application_get_default(), NOTE, n);
}

static void forget_note(void)
{
    g_clear_pointer(&noted, g_free);
    g_application_withdraw_notification(g_application_get_default(), NOTE);
}

/* Whether something still goes on, or a message waits to be read. */
static bool busy(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (tv->busy)
            return true;
    }
    return front_has_dialogs() || activity_running(NULL);
}

static gboolean check(gpointer data)
{
    g_autofree char *names = NULL;
    /* What was still being worked on when the window was closed. */
    for (guint i = 0; hidden && i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (tv->vault && !vault_is_out(tv) && !tv->busy && !activity_running(tv))
            leave(&tv, 1, LEAVE_STAY);
    }
    if (hidden && vaults_mounted(&names)) {
        show_note(names, true);
        return G_SOURCE_CONTINUE;
    }
    if (hidden && busy())
        return G_SOURCE_CONTINUE;
    timer = 0;
    if (hidden) {
        forget_note();
        front_end();
    }
    return G_SOURCE_REMOVE;
}

bool background_begin(bool quietly)
{
    g_autofree char *names = NULL;
    if (!vaults_mounted(&names))
        return false;
    if (!hidden)
        g_application_hold(g_application_get_default());
    hidden = true;
    show_note(names, quietly);
    front_hide();
    if (!timer)
        timer = g_timeout_add_seconds(2, check, NULL);
    return true;
}

void background_end(void)
{
    if (!hidden)
        return;
    hidden = false;
    forget_note();
    g_application_release(g_application_get_default());
}
