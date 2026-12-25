/* TuxFS - keeps derived vault keys in the desktop's keyring.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Speaks the freedesktop.org Secret Service protocol, which GNOME Keyring,
 * KWallet and KeePassXC all offer. What is stored is the key derived from the
 * password, as DroidFS does it, so a password used elsewhere is not exposed. */
#include <string.h>

#include "app.h"
#include "core/crypto.h"

#define SERVICE     "org.freedesktop.secrets"
#define ROOT        "/org/freedesktop/secrets"
#define IFACE(x)    "org.freedesktop.Secret." x
#define SCHEMA      "org.tuxfs.VaultKey"

typedef struct {
    GDBusConnection *bus;
    char            *session;
} Keyring;

static GVariant *call(Keyring *k, const char *path, const char *iface,
                      const char *method, GVariant *args, const char *type,
                      GError **error)
{
    GVariant *r = g_dbus_connection_call_sync(
        k->bus, SERVICE, path, iface, method, args, G_VARIANT_TYPE(type),
        G_DBUS_CALL_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION, 30000, NULL, error);
    if (!r && error && *error)
        g_dbus_error_strip_remote_error(*error);
    return r;
}

static void keyring_close(Keyring *k)
{
    if (k->session)
        g_dbus_connection_call_sync(k->bus, SERVICE, k->session,
                                    IFACE("Session"), "Close", NULL, NULL, 0,
                                    2000, NULL, NULL);
    g_clear_object(&k->bus);
    g_clear_pointer(&k->session, g_free);
}
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(Keyring, keyring_close)

/* KWallet is a Secret Service only while it runs, and many versions of it start
 * for nothing but their own name. */
static bool start_kwallet(GDBusConnection *bus)
{
    static const char *const names[] = {"org.kde.kwalletd6", "org.kde.kwalletd5"};
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autoptr(GVariant) r = g_dbus_connection_call_sync(
            bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
            "org.freedesktop.DBus", "StartServiceByName",
            g_variant_new("(su)", names[i], 0), NULL, 0, 15000, NULL, NULL);
        if (r)
            return true;
    }
    return false;
}

static bool open_session(Keyring *k, GError **error)
{
    /* "plain": the bus is private to this user anyway. */
    g_autoptr(GVariant) r =
        call(k, ROOT, IFACE("Service"), "OpenSession",
             g_variant_new("(sv)", "plain", g_variant_new_string("")), "(vo)", error);
    if (r)
        g_variant_get(r, "(vo)", NULL, &k->session);
    return r != NULL;
}

static bool keyring_open(Keyring *k, GError **error)
{
    g_autoptr(GError) e = NULL;
    k->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &e);
    if (k->bus && !open_session(k, &e) &&
        g_error_matches(e, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) &&
        start_kwallet(k->bus))
        for (int i = 0; i < 20 && !k->session; i++) {   /* up to two seconds */
            g_usleep(100000);
            g_clear_error(&e);
            open_session(k, &e);
        }
    if (!k->session)
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "no keyring is available (%s)", e ? e->message : "?");
    return k->session != NULL;
}

/* ---- prompts: the keyring asks the user something in its own window ------------- */

typedef struct {
    GMainLoop *loop;
    bool       ok;
} Waiting;

static void prompt_completed(GDBusConnection *c, const char *sender,
                             const char *path, const char *iface,
                             const char *signal, GVariant *args, gpointer data)
{
    Waiting *w = data;
    gboolean dismissed = TRUE;
    if (g_variant_is_of_type(args, G_VARIANT_TYPE("(bv)")))
        g_variant_get(args, "(bv)", &dismissed, NULL);
    w->ok = !dismissed;
    g_main_loop_quit(w->loop);
}

static gboolean prompt_timeout(gpointer data)
{
    g_main_loop_quit(((Waiting *)data)->loop);
    return G_SOURCE_REMOVE;
}

static bool prompt(Keyring *k, const char *path, GError **error)
{
    if (g_str_equal(path, "/"))
        return true;                /* nothing to ask */
    GMainContext *ctx = g_main_context_new();
    Waiting w = {g_main_loop_new(ctx, FALSE), false};
    g_main_context_push_thread_default(ctx);
    guint sub = g_dbus_connection_signal_subscribe(
        k->bus, SERVICE, IFACE("Prompt"), "Completed", path, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, prompt_completed, &w, NULL);
    GSource *limit = g_timeout_source_new_seconds(180);
    g_source_set_callback(limit, prompt_timeout, &w, NULL);
    g_source_attach(limit, ctx);
    g_autoptr(GVariant) r = call(k, path, IFACE("Prompt"), "Prompt",
                                 g_variant_new("(s)", ""), "()", error);
    if (r) {
        g_main_loop_run(w.loop);
        if (!w.ok)
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CANCELLED,
                                "the keyring stayed locked");
    }
    g_dbus_connection_signal_unsubscribe(k->bus, sub);
    g_source_destroy(limit);
    g_source_unref(limit);
    g_main_context_pop_thread_default(ctx);
    g_main_loop_unref(w.loop);
    g_main_context_unref(ctx);
    return w.ok;
}

static bool unlock(Keyring *k, const char *object, GError **error)
{
    const char *objects[] = {object, NULL};
    g_autofree char *path = NULL;
    g_autoptr(GVariant) r = call(k, ROOT, IFACE("Service"), "Unlock",
                                 g_variant_new("(^ao)", objects), "(aoo)",
                                 error);
    if (!r)
        return false;
    g_variant_get(r, "(aoo)", NULL, &path);
    return prompt(k, path, error);
}

/* ---- items ---------------------------------------------------------------------------- */

static GVariant *attributes(const char *id)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{ss}"));
    g_variant_builder_add(&b, "{ss}", "xdg:schema", SCHEMA);
    g_variant_builder_add(&b, "{ss}", "vault", id);
    return g_variant_builder_end(&b);
}

/* Path of the item, or NULL without an error if there is none. */
static char *find_item(Keyring *k, const char *id, GError **error)
{
    g_auto(GStrv) open = NULL, locked = NULL;
    g_autoptr(GVariant) r =
        call(k, ROOT, IFACE("Service"), "SearchItems",
             g_variant_new("(@a{ss})", attributes(id)), "(aoao)", error);
    if (!r)
        return NULL;
    g_variant_get(r, "(^ao^ao)", &open, &locked);
    if (open[0])
        return g_strdup(open[0]);
    if (locked[0] && unlock(k, locked[0], error))
        return g_strdup(locked[0]);
    return NULL;
}

bool keyring_load(const char *id, VaultKey *key, GError **error)
{
    g_auto(Keyring) k = {0};
    if (!keyring_open(&k, error))
        return false;
    g_autofree char *item = find_item(&k, id, error);
    if (!item)
        return false;
    g_autoptr(GVariant) r = call(&k, item, IFACE("Item"), "GetSecret",
                                 g_variant_new("(o)", k.session),
                                 "((oayays))", error);
    if (!r)
        return false;
    g_autoptr(GVariant) value = NULL;
    g_variant_get(r, "((oay@ays))", NULL, NULL, &value, NULL);
    gsize n;
    gconstpointer data = g_variant_get_fixed_array(value, &n, 1);
    if (!n || n > VAULT_MAX_KEY) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "the saved key is damaged");
        return false;
    }
    key->data = secret_new(VAULT_MAX_KEY);
    key->len = n;
    memcpy(key->data, data, n);
    wipe((void *)data, n);
    return true;
}

/* The keyring for everything. A new account may not have one yet; then the desktop
 * asks for a password and makes one. */
static char *default_collection(Keyring *k, GError **error)
{
    const char *desktop = g_getenv("XDG_CURRENT_DESKTOP");
    bool kde = desktop && strstr(desktop, "KDE");
    for (bool made = false;; made = true) {
        g_autofree char *path = NULL, *question = NULL;
        g_autoptr(GVariant) r = call(k, ROOT, IFACE("Service"), "ReadAlias",
                                     g_variant_new("(s)", "default"), "(o)", error);
        if (!r)
            return NULL;
        g_variant_get(r, "(o)", &path);
        if (!g_str_equal(path, "/"))
            return g_steal_pointer(&path);
        if (made)
            break;
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", IFACE("Collection.Label"),
                              g_variant_new_string(kde ? "kdewallet"
                                                       : "Default keyring"));
        g_autoptr(GVariant) c = call(k, ROOT, IFACE("Service"), "CreateCollection",
                                     g_variant_new("(a{sv}s)", &props, "default"),
                                     "(oo)", error);
        if (!c)
            return NULL;
        g_variant_get(c, "(oo)", NULL, &question);
        if (!prompt(k, question, error))
            return NULL;
    }
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                        "the desktop has no default keyring");
    return NULL;
}

bool keyring_store(const char *id, const char *label, const uint8_t *key,
                   size_t len, GError **error)
{
    g_auto(Keyring) k = {0};
    if (!keyring_open(&k, error))
        return false;
    g_autofree char *collection = default_collection(&k, error), *path = NULL;
    if (!collection || !unlock(&k, collection, error))
        return false;
    g_autofree char *title = g_strdup_printf("TuxFS vault “%s”", label);
    GVariantBuilder props;
    g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&props, "{sv}", IFACE("Item.Label"),
                          g_variant_new_string(title));
    g_variant_builder_add(&props, "{sv}", IFACE("Item.Attributes"),
                          attributes(id));
    g_autoptr(GVariant) r = call(
        &k, collection, IFACE("Collection"), "CreateItem",
        g_variant_new("(a{sv}(o@ay@ays)b)", &props, k.session,
                      g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, "", 0, 1),
                      g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, key, len, 1),
                      "application/octet-stream", TRUE),
        "(oo)", error);
    if (!r)
        return false;
    g_variant_get(r, "(oo)", NULL, &path);
    return prompt(&k, path, error);
}

bool keyring_delete(const char *id, GError **error)
{
    g_auto(Keyring) k = {0};
    if (!keyring_open(&k, error))
        return false;
    g_autofree char *item = find_item(&k, id, error), *path = NULL;
    if (!item)
        return error == NULL || *error == NULL;
    g_autoptr(GVariant) r =
        call(&k, item, IFACE("Item"), "Delete", NULL, "(o)", error);
    if (!r)
        return false;
    g_variant_get(r, "(o)", &path);
    return prompt(&k, path, error);
}
