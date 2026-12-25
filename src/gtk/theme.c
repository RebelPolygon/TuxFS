/* TuxFS - colours: light, dark, black, and what stands out in them.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

const char *const accent_names[] = {"Green", "Blue", "Purple", "Pink", "Red",
                                    "Orange", "Yellow", NULL};

/* For dark and for light backgrounds. */
static const char *const accents[][2] = {
    {"#4fd693", "#178a55"}, {"#74b0ff", "#1f6fd6"}, {"#b99cff", "#7348d6"},
    {"#ff94c8", "#c2357f"}, {"#ff8a80", "#c8372d"}, {"#ffab66", "#b85c0a"},
    {"#f2d15c", "#8a6c00"}};

static bool system_dark;
static GtkCssProvider *colors;

static bool is_dark(void)
{
    return settings.theme == THEME_SYSTEM ? system_dark
                                          : settings.theme != THEME_LIGHT;
}

/* GTK draws a few things by itself. From 4.20 on, there is another setting for it;
 * which one is there depends on the computer, not on where this was built. */
static void tell_gtk(gboolean dark)
{
    GtkSettings *s = gtk_settings_get_default();
    GParamSpec *p = g_object_class_find_property(G_OBJECT_GET_CLASS(s),
                                                 "gtk-interface-color-scheme");
    if (p && G_TYPE_IS_ENUM(p->value_type)) {
        GEnumClass *c = g_type_class_ref(p->value_type);
        GEnumValue *v = g_enum_get_value_by_nick(c, dark ? "dark" : "light");
        if (v)
            g_object_set(s, p->name, v->value, NULL);
        g_type_class_unref(c);
    } else {
        g_object_set(s, "gtk-application-prefer-dark-theme", dark, NULL);
    }
}

static void load_css(GtkCssProvider *to, const char *css)
{
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_css_provider_load_from_string(to, css);
#else
    gtk_css_provider_load_from_data(to, css, -1);
#endif
}

void theme_apply(void)
{
    bool dark = is_dark(), black = settings.theme == THEME_BLACK;
    const char *accent = accents[settings.accent][dark ? 0 : 1];
    g_autofree char *css = g_strdup_printf(
        "@define-color tf_accent %s;\n"
        "@define-color tf_glow %s;\n"      /* the accent on black */
        "@define-color tf_on_accent %s;\n"
        "@define-color tf_bg %s;\n@define-color tf_side %s;\n"
        "@define-color tf_raised %s;\n@define-color tf_field %s;\n"
        "@define-color tf_text %s;\n@define-color tf_dim %s;\n"
        "@define-color tf_line %s;\n@define-color tf_hover %s;\n"
        "@define-color tf_press %s;\n@define-color tf_danger %s;\n"
        "@define-color tf_warn %s;\n@define-color tf_shadow %s;\n",
        accent, accents[settings.accent][0], dark ? "#10201a" : "#ffffff",
        black ? "#000000" : dark ? "#191c1e" : "#ffffff",
        black ? "#0a0b0c" : dark ? "#202427" : "#f2f5f3",
        black ? "#16181a" : dark ? "#2a2f33" : "#ffffff",
        black ? "#121415" : dark ? "#25292c" : "#f2f5f3",
        dark ? "#e9edeb" : "#1a211e", dark ? "#9aa5a0" : "#5d6b65",
        dark ? "alpha(white,.09)" : "alpha(black,.10)",
        dark ? "alpha(white,.06)" : "alpha(black,.05)",
        dark ? "alpha(white,.12)" : "alpha(black,.10)",
        dark ? "#ff8a80" : "#c8372d", dark ? "#ffc266" : "#a35c00",
        dark ? "alpha(black,.45)" : "alpha(black,.16)");
    load_css(colors, css);
    tell_gtk(dark);
}

static void scheme_changed(GVariant *value)
{
    /* The value may be wrapped once more, depending on the portal. */
    g_autoptr(GVariant) v = g_variant_ref(value);
    while (g_variant_is_of_type(v, G_VARIANT_TYPE_VARIANT)) {
        GVariant *inner = g_variant_get_variant(v);
        g_variant_unref(v);
        v = inner;
    }
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32)) {
        system_dark = g_variant_get_uint32(v) == 1;
        theme_apply();
    }
}

static void scheme_read(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GVariant) r =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
    if (r) {
        g_autoptr(GVariant) v = g_variant_get_child_value(r, 0);
        scheme_changed(v);
    }
}

static void setting_changed(GDBusConnection *c, const char *sender,
                            const char *path, const char *iface,
                            const char *signal, GVariant *params, gpointer data)
{
    const char *ns, *key;
    g_autoptr(GVariant) v = NULL;
    if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(ssv)")))
        return;
    g_variant_get(params, "(&s&sv)", &ns, &key, &v);
    if (g_str_equal(ns, "org.freedesktop.appearance") &&
        g_str_equal(key, "color-scheme"))
        scheme_changed(v);
}

static void got_bus(GObject *src, GAsyncResult *res, gpointer data)
{
    GDBusConnection *bus = g_bus_get_finish(res, NULL);
    if (!bus)
        return;                     /* no desktop session: keep the default */
    g_dbus_connection_signal_subscribe(
        bus, "org.freedesktop.portal.Desktop", "org.freedesktop.portal.Settings",
        "SettingChanged", "/org/freedesktop/portal/desktop", NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, setting_changed, NULL, NULL);
    g_dbus_connection_call(
        bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Settings", "Read",
        g_variant_new("(ss)", "org.freedesktop.appearance", "color-scheme"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, scheme_read,
        NULL);
}

/* On X11 without a compositor nothing is see-through: shadows and round corners
 * would leave black edges. */
static void composited_changed(GdkDisplay *display, GParamSpec *p, gpointer css)
{
    load_css(css, gdk_display_is_composited(display) ? "" :
        "popover { background: @tf_raised; }"
        "popover > contents { box-shadow: none; border-radius: 0; margin: 0; }"
        "tooltip { border-radius: 0; margin: 0; }");
}

void theme_init(void)
{
    GdkDisplay *display = gdk_display_get_default();
    GtkCssProvider *css = gtk_css_provider_new();
    gboolean dark = FALSE;
    /* Desktops without the portal say it this way. */
    g_object_get(gtk_settings_get_default(),
                 "gtk-application-prefer-dark-theme", &dark, NULL);
    system_dark = dark;
    /* Ours is a theme of its own; starting from another one would only mix. */
    g_object_set(gtk_settings_get_default(), "gtk-theme-name", "Default", NULL);
    colors = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(css, "/org/tuxfs/TuxFS/style.css");
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(colors),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    g_signal_connect_data(display, "notify::composited",
                          G_CALLBACK(composited_changed), css,
                          (GClosureNotify)(void (*)(void))g_object_unref, 0);
    composited_changed(display, NULL, css);
    theme_apply();
    g_bus_get(G_BUS_TYPE_SESSION, NULL, got_bus, NULL);
}
