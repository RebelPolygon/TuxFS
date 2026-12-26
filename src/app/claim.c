/* TuxFS - several of them can run at the same time, but only one has a vault open.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two that write to the same vault would not know of each other's changes, which can cost
 * files, above all with CryFS. Whoever works with a vault holds a lock on a small file for
 * it, which also says who that is. The kernel lets go of it when the program ends, however
 * that happens. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "app.h"
#include "front.h"

/* In memory, as it only matters until the computer is switched off. */
static char *lock_path(const TfVault *tv)
{
    g_autofree char *real = realpath(tv->path, NULL);
    g_autofree char *sum =
        g_compute_checksum_for_string(G_CHECKSUM_SHA256, real ? real : tv->path, -1);
    g_autofree char *name = g_strdup_printf("%.32s.lock", sum);
    return run_path(name);
}

bool vault_claim(TfVault *tv, GError **error)
{
    if (tv->claims++)
        return true;
    g_autofree char *path = lock_path(tv);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK) {
        close(fd);
        tv->claims--;
        g_set_error_literal(error, VAULT_ERROR, VAULT_ERROR_IN_USE,
                            "Another TuxFS has this vault open. Lock it there first.");
        return false;
    }
    /* Without a place for such files, it has to do without. */
    tv->claim = fd;
    if (fd >= 0 && (ftruncate(fd, 0) || write(fd, app_icon(), strlen(app_icon())) < 0))
        g_debug("%s: %s", path, g_strerror(errno));
    return true;
}

void vault_release(TfVault *tv)
{
    if (!tv->claims || --tv->claims)
        return;
    if (tv->claim >= 0)
        close(tv->claim);           /* the file stays: somebody may just have opened it */
    tv->claim = -1;
}

/* ---- taking it over -------------------------------------------------------------------- */

/* The name of the one that has it, on the session bus. */
static char *holder(TfVault *tv)
{
    g_autofree char *path = lock_path(tv);
    char *name = NULL;
    if (!g_file_get_contents(path, &name, NULL, NULL) || !g_application_id_is_valid(name) ||
        g_str_equal(name, app_icon()))
        g_clear_pointer(&name, g_free);
    return name;
}

#define WAIT_SECONDS 120            /* the other one may have questions */

typedef struct {
    TfVault *tv;
    gint64   until;
    guint    timer;
    bool     over;                  /* nobody waits for it any more */
} Handover;

static void handover_free(Handover *h)
{
    g_object_unref(h->tv);
    g_free(h);
}

static void handover_end(Handover *h, bool ours)
{
    TfVault *tv = g_object_ref(h->tv);
    h->over = true;
    tv->handover = NULL;
    tv->busy = false;
    tv->step = NULL;
    if (h->timer)
        handover_free(h);           /* else handover_asked() is still to come */
    tf_vault_changed(tv);
    if (ours)
        front_retry(tv, 0);
    g_object_unref(tv);
}

void vault_stop_waiting(TfVault *tv)
{
    Handover *h = tv->handover;
    if (!h)
        return;
    if (h->timer)
        g_source_remove(h->timer);
    handover_end(h, false);
}

static gboolean handover_look(gpointer data)
{
    Handover *h = data;
    if (vault_claim(h->tv, NULL)) {
        vault_release(h->tv);
        handover_end(h, true);
        return G_SOURCE_REMOVE;
    }
    if (g_get_monotonic_time() < h->until)
        return G_SOURCE_CONTINUE;
    g_autofree char *title = g_strdup_printf("“%s” is still in use in the other window",
                                             h->tv->name);
    handover_end(h, false);
    tell(title, "Maybe there is a question to be answered. Then unlock the vault here again.");
    return G_SOURCE_REMOVE;
}

/* The other one may be done with it by now. */
static bool is_free(TfVault *tv)
{
    const bool yes = vault_claim(tv, NULL);
    if (yes)
        vault_release(tv);
    return yes;
}

static void tell_elsewhere(void)
{
    tell("The other TuxFS does not answer",
         "It may belong to another session of yours. Lock the vault there, then unlock it "
         "here again.");
}

static void handover_asked(GObject *src, GAsyncResult *res, gpointer data)
{
    Handover *h = data;
    g_autoptr(GVariant) r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
    if (r && !h->over) {
        h->timer = g_timeout_add(100, handover_look, h);
        return;
    }
    if (!h->over) {
        const bool ours = is_free(h->tv);
        handover_end(h, ours);
        if (!ours)
            tell_elsewhere();
    }
    handover_free(h);
}

static void handover_answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    g_autofree char *name = holder(tv);
    GDBusConnection *bus = g_application_get_dbus_connection(g_application_get_default());
    if (response != 1 || tv->busy || tv->vault)
        return;
    if (is_free(tv)) {
        front_retry(tv, 0);
        return;
    }
    if (!name || !bus) {
        tell_elsewhere();
        return;
    }
    Handover *h = g_new0(Handover, 1);
    h->tv = g_object_ref(tv);
    h->until = g_get_monotonic_time() + WAIT_SECONDS * G_USEC_PER_SEC;
    tv->handover = h;
    tv->busy = true;
    tv->step = "Waiting for the other window";
    tv->step_done = tv->step_total = 0;
    tf_vault_changed(tv);
    g_autofree char *dotless = g_strdelimit(g_strdup(name), ".", '/');
    g_autofree char *object = g_strconcat("/", dotless, NULL);
    GVariantBuilder args, extra;
    g_variant_builder_init(&args, G_VARIANT_TYPE("av"));
    g_variant_builder_add(&args, "v", g_variant_new_bytestring(tv->path));
    g_variant_builder_init(&extra, G_VARIANT_TYPE_VARDICT);
    g_dbus_connection_call(bus, name, object, "org.gtk.Actions", "Activate",
                           g_variant_new("(sava{sv})", "hand-over", &args, &extra), NULL,
                           G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL, handover_asked, h);
}

void vault_offer_handover(TfVault *tv)
{
    g_autofree char *title =
        g_strdup_printf("“%s” is in use in the other TuxFS window", tv->name);
    Question q = {.title = title,
                  .body = "Only one of them can work with it, so that no changes get lost.",
                  .labels = {"Cancel", "Lock it there, open it here"}};
    front_ask(&q, handover_answered, g_object_ref(tv));
}

/* The other side of it. */
void vault_hand_over(GVariant *path)
{
    const char *p = g_variant_is_of_type(path, G_VARIANT_TYPE_BYTESTRING)
                        ? g_variant_get_bytestring(path) : "";
    TfVault *tv = *p ? vaults_find_path(p) : NULL;
    if (!tv)
        return;
    tv->wanted = g_get_monotonic_time() + WAIT_SECONDS * G_USEC_PER_SEC;
    if (tv->vault)
        leave(&tv, 1, LEAVE_STAY);
    else
        activity_yield(tv);         /* it may be updating the repair data */
}
