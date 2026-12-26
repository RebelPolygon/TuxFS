/* TuxFS - an icon in the system tray, if the user wants to have one.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * GTK has no such icons any more, but desktops do not ask for much: an object on the session
 * bus that tells which icon to show, and another one for its menu. They are known as
 * "StatusNotifierItem" and "com.canonical.dbusmenu". KDE, Xfce, Cinnamon, LXQt and others have
 * a place for them, GNOME has one with an extension. */
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "front.h"
#include "icon-svg.h"               /* made from data/org.tuxfs.TuxFS.svg */

#define ITEM      "org.kde.StatusNotifierItem"
#define ITEM_PATH "/StatusNotifierItem"
#define MENU      "com.canonical.dbusmenu"
#define MENU_PATH "/StatusNotifierItem/Menu"
#define WATCHER   "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"

static GDBusConnection *bus;
static bool watcher, host;          /* the desktop keeps a list of such icons, and shows them */
static bool seen;                   /* it did so at least once */
static bool shown;                  /* ours is on that list */
static guint item_object, menu_object, name;
static int percent = -1;            /* of what is being worked on; -1: nothing */
static guint soon;

static void ask_for_host(void);

/* ---- pictures ---------------------------------------------------------------------------- */

/* The penguin that is a lock, in 16 by 16 points. Only filled shapes: desktops can give those
 * another colour. */
#define BODY "M4.1 6.25h7.8a2.6 2.6 0 0 1 2.6 2.6v3.8a2.6 2.6 0 0 1-2.6 2.6H4.1a2.6 2.6 0 0 1-2.6-2.6V8.85a2.6 2.6 0 0 1 2.6-2.6z" \
             "M8 8.75C7.3 7.3 3.9 7.3 3.9 10.1 3.9 12.6 5.3 14.1 8 14.1s4.1-1.5 4.1-4C12.1 7.3 8.7 7.3 8 8.75z"
#define FACE "M5.2 10a.95 1.05 0 1 0 1.9 0a.95 1.05 0 1 0-1.9 0z" \
             "M8.9 10a.95 1.05 0 1 0 1.9 0a.95 1.05 0 1 0-1.9 0z" \
             "M6.6 11.75C7.2 11.25 8.8 11.25 9.4 11.75 9.4 12.2 8.5 13.1 8 13.1S6.6 12.2 6.6 11.75z"
#define SHUT "M3.9 7V4.9a4.1 4.1 0 0 1 8.2 0V7h-1.7V4.9a2.4 2.4 0 0 0-4.8 0V7z"
#define OPEN "M3.9 7V4.4a4.1 4.1 0 0 1 8.2 0h-1.7a2.4 2.4 0 0 0-4.8 0V7z"

/* color: NULL for that of the desktop, which puts it there itself. The class is KDE's way to do
 * so, and "-symbolic" at the end of the name is that of the others. Some do not: the grey can
 * be seen on bright and on dark panels. */
static char *plain_svg(const char *color, bool open)
{
    g_autofree char *fill = color ? g_strdup_printf("fill=\"%s\"", color)
                                  : g_strdup("class=\"ColorScheme-Text\" fill=\"currentColor\"");
    return g_strdup_printf(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\" viewBox=\"0 0 16 16\">"
        "%s<path %s d=\"%s\"/><path %s fill-rule=\"evenodd\" d=\"" BODY "\"/>"
        "<path %s d=\"" FACE "\"/></svg>\n",
        color ? "" : "<style type=\"text/css\" id=\"current-color-scheme\">"
                     ".ColorScheme-Text{color:#949494;}</style>",
        fill, open ? OPEN : SHUT, fill, fill);
}

static void replace(GString *s, const char *old, const char *new)
{
    g_string_replace(s, old, new, 0);
}

/* The program's own icon. While a vault is open, so is the lock, and it is not green. */
static char *coloured_svg(bool open)
{
    GString *s = g_string_new(ICON_SVG);
    if (open) {
        replace(s, "M38 56V36a26 26 0 0 1 52 0v20", "M38 56V34a26 26 0 0 1 52 0v-2");
        replace(s, "M38 55V36a26 26 0 0 1 52 0v19", "M38 55V34a26 26 0 0 1 52 0v-2");
        replace(s, "#167a4a", "#a85a08");
        replace(s, "#5fe3a1", "#ffd27a");
        replace(s, "#1f9d62", "#f08c1a");
    }
    return g_string_free(s, FALSE);
}

static bool any_open(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (tv->vault)
            return true;
    }
    return false;
}

/* The desktop reads the icon from a file. It is where nothing gets to the disk. */
static char *icon_folder(void)
{
    return run_path("icons");       /* KDE wants just this name */
}

static char *icon_name(void)
{
    static const char *const looks[] = {"colour", "colour", "symbolic", "white", "black"};
    const bool open = any_open();
    g_autofree char *folder = icon_folder(), *file = NULL, *svg = NULL;
    char *known = g_strdup_printf("tuxfs-%s-%s", open ? "open" : "locked",
                                  looks[settings.tray]);
    file = g_strdup_printf("%s/%s.svg", folder, known);
    if (!g_file_test(file, G_FILE_TEST_EXISTS)) {
        g_mkdir_with_parents(folder, 0700);
        svg = settings.tray == TRAY_WHITE   ? plain_svg("#ffffff", open)
              : settings.tray == TRAY_BLACK ? plain_svg("#1b2226", open)
              : settings.tray == TRAY_PANEL ? plain_svg(NULL, open)
                                            : coloured_svg(open);
        g_file_set_contents(file, svg, -1, NULL);
    }
    return known;
}

/* ---- the menu ---------------------------------------------------------------------------- */

typedef struct {
    int   id;
    char *label;                    /* NULL: a line between groups */
    bool  off;                      /* cannot be chosen now */
} Entry;

enum { SHOW = 1, MORE, LOCK_ALL, SETTINGS, QUIT, LINE_1, LINE_2, VAULTS = 100 };
#define MOST_VAULTS 15

static GArray *entries;             /* of Entry */
static guint revision = 1;

static void entry_clear(gpointer data)
{
    g_free(((Entry *)data)->label);
}

/* takes label */
static void add(GArray *to, int id, char *label, bool off)
{
    const Entry e = {id, label, off};
    g_array_append_val(to, e);
}

/* The same number for a vault as long as the program runs, so that a click never gets to
 * another one. It is odd for locking and even for unlocking. */
static int number_of(const TfVault *tv)
{
    static GPtrArray *known;
    guint i = 0;
    if (!known)
        known = g_ptr_array_new_with_free_func(g_free);
    while (i < known->len && !g_str_equal(known->pdata[i], tv->id))
        i++;
    if (i == known->len)
        g_ptr_array_add(known, g_strdup(tv->id));
    return VAULTS + 2 * (int)i + (tv->vault ? 1 : 0);
}

static GArray *entries_now(void)
{
    GArray *a = g_array_new(FALSE, FALSE, sizeof(Entry));
    const guint n = g_list_model_get_n_items(vaults());
    g_array_set_clear_func(a, entry_clear);
    add(a, SHOW, g_strdup("Show TuxFS"), false);
    if (n)
        add(a, LINE_1, NULL, false);
    for (guint i = 0; i < MIN(n, MOST_VAULTS); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        add(a, number_of(tv),
            g_strdup_printf(tv->vault ? "Lock “%s”" : "Unlock “%s”…", tv->name), tv->busy);
    }
    if (n > MOST_VAULTS)
        add(a, MORE, g_strdup("More vaults…"), false);
    if (n > 1)
        add(a, LOCK_ALL, g_strdup("Lock all vaults"), !any_open());
    add(a, LINE_2, NULL, false);
    add(a, SETTINGS, g_strdup("Settings…"), false);
    add(a, QUIT, g_strdup("Quit"), false);
    return a;
}

static bool same_entries(const GArray *a, const GArray *b)
{
    bool same = a && b && a->len == b->len;
    for (guint i = 0; same && i < a->len; i++) {
        const Entry *x = &g_array_index(a, Entry, i), *y = &g_array_index(b, Entry, i);
        same = x->id == y->id && x->off == y->off && !g_strcmp0(x->label, y->label);
    }
    return same;
}

static const Entry *entry_of(int id)
{
    for (guint i = 0; entries && i < entries->len; i++)
        if (g_array_index(entries, Entry, i).id == id)
            return &g_array_index(entries, Entry, i);
    return NULL;
}

static bool wanted(const char *const *names, const char *property)
{
    return !names || !*names || g_strv_contains(names, property);
}

/* a{sv}. e: NULL for the menu as a whole */
static GVariant *entry_properties(const Entry *e, const char *const *names)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    if (!e && wanted(names, "children-display"))
        g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
    if (e && !e->label && wanted(names, "type"))
        g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
    if (e && e->label && wanted(names, "label")) {
        g_auto(GStrv) parts = g_strsplit(e->label, "_", -1);    /* it marks a key otherwise */
        g_autofree char *label = g_strjoinv("__", parts);
        g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(label));
    }
    /* It need not be told that it can be chosen. But KDE would leave it as it was before. */
    if (e && e->label && wanted(names, "enabled"))
        g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(!e->off));
    return g_variant_builder_end(&b);
}

/* (ia{sv}av) */
static GVariant *layout(int id, int depth, const char *const *names)
{
    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    for (guint i = 0; !id && depth && i < entries->len; i++)
        g_variant_builder_add(&children, "v",
                              layout(g_array_index(entries, Entry, i).id, 0, names));
    return g_variant_new("(i@a{sv}av)", id, entry_properties(entry_of(id), names), &children);
}

static void chosen(int id)
{
    if (!entry_of(id))              /* it has changed since */
        return;
    if (id == SHOW || id == MORE) {
        app_show();
    } else if (id == LOCK_ALL) {
        leave_all(LEAVE_STAY);
    } else if (id == SETTINGS) {
        app_show();
        front_prefs();
    } else if (id == QUIT) {
        leave_all(LEAVE_QUIT);
    }
    for (guint i = 0; id >= VAULTS && i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (number_of(tv) != id)
            continue;
        if (tv->vault) {
            leave(&(TfVault *){tv}, 1, LEAVE_STAY);
        } else {
            app_show();
            front_select(tv);
        }
        return;
    }
}

static void menu_call(GDBusConnection *c, const char *sender, const char *path,
                      const char *interface, const char *method, GVariant *args,
                      GDBusMethodInvocation *call, gpointer data)
{
    if (g_str_equal(method, "GetLayout")) {
        g_autofree const char **names = NULL;
        int id, depth;
        g_variant_get(args, "(ii^a&s)", &id, &depth, &names);
        if (id && !entry_of(id))
            g_dbus_method_invocation_return_error(call, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                                                  "There is no entry %d", id);
        else
            g_dbus_method_invocation_return_value(
                call, g_variant_new("(u@(ia{sv}av))", revision, layout(id, depth, names)));
    } else if (g_str_equal(method, "GetGroupProperties")) {
        g_autofree const char **names = NULL;
        g_autoptr(GVariantIter) ids = NULL;
        GVariantBuilder b;
        int id;
        g_variant_get(args, "(ai^a&s)", &ids, &names);
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
        for (guint i = 0; !g_variant_iter_n_children(ids) && i < entries->len; i++) {
            const Entry *e = &g_array_index(entries, Entry, i);
            g_variant_builder_add(&b, "(i@a{sv})", e->id, entry_properties(e, names));
        }
        while (g_variant_iter_next(ids, "i", &id))
            if (!id || entry_of(id))
                g_variant_builder_add(&b, "(i@a{sv})", id, entry_properties(entry_of(id), names));
        g_dbus_method_invocation_return_value(call, g_variant_new("(a(ia{sv}))", &b));
    } else if (g_str_equal(method, "GetProperty")) {
        const char *names[] = {NULL, NULL};
        int id;
        g_variant_get(args, "(i&s)", &id, &names[0]);
        g_autoptr(GVariant) all = g_variant_ref_sink(entry_properties(entry_of(id), names));
        g_autoptr(GVariant) v = g_variant_lookup_value(all, names[0], NULL);
        if (v)
            g_dbus_method_invocation_return_value(call, g_variant_new("(v)", v));
        else
            g_dbus_method_invocation_return_error(call, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
                                                  "%d has no %s", id, names[0]);
    } else if (g_str_equal(method, "Event")) {
        const char *what;
        int id;
        g_variant_get(args, "(i&s@vu)", &id, &what, NULL, NULL);
        g_dbus_method_invocation_return_value(call, NULL);
        if (g_str_equal(what, "clicked"))
            chosen(id);
    } else if (g_str_equal(method, "EventGroup")) {
        g_autoptr(GVariantIter) events = NULL;
        const char *what;
        int id, clicked = 0;
        g_variant_get(args, "(a(isvu))", &events);
        while (g_variant_iter_next(events, "(i&s@vu)", &id, &what, NULL, NULL))
            if (g_str_equal(what, "clicked"))
                clicked = id;
        g_dbus_method_invocation_return_value(call, g_variant_new("(ai)", NULL));
        if (clicked)
            chosen(clicked);
    } else if (g_str_equal(method, "AboutToShow")) {
        g_dbus_method_invocation_return_value(call, g_variant_new("(b)", FALSE));
    } else {                        /* AboutToShowGroup */
        g_dbus_method_invocation_return_value(call, g_variant_new("(aiai)", NULL, NULL));
    }
}

static GVariant *menu_property(GDBusConnection *c, const char *sender, const char *path,
                               const char *interface, const char *property, GError **error,
                               gpointer data)
{
    return g_str_equal(property, "Version")         ? g_variant_new_uint32(3)
           : g_str_equal(property, "TextDirection") ? g_variant_new_string("ltr")
           : g_str_equal(property, "Status")        ? g_variant_new_string("normal")
                                                    : g_variant_new_strv(NULL, 0);
}

/* ---- the icon ---------------------------------------------------------------------------- */

static char *title(void)
{
    return g_strdup(g_str_has_suffix(app_icon(), ".Qt") ? "TuxFS Qt" : "TuxFS");
}

/* What is shown when the pointer rests on it. */
static char *about(void)
{
    guint open = 0;
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        open += tv->vault != NULL;
    }
    g_autofree char *state = !open       ? g_strdup("All vaults are locked")
                             : open == 1 ? g_strdup("1 vault is open")
                                         : g_strdup_printf("%u vaults are open", open);
    return percent < 0 ? g_steal_pointer(&state) : g_strdup_printf("%s · %d %%", state, percent);
}

static GVariant *no_pictures(void)
{
    return g_variant_new_array(G_VARIANT_TYPE("(iiay)"), NULL, 0);
}

static GVariant *item_property(GDBusConnection *c, const char *sender, const char *path,
                               const char *interface, const char *property, GError **error,
                               gpointer data)
{
    g_autofree char *text = NULL;
    if (g_str_equal(property, "ItemIsMenu"))
        return g_variant_new_boolean(FALSE);
    if (g_str_equal(property, "WindowId"))
        return g_variant_new_int32(0);
    if (g_str_equal(property, "Menu"))
        return g_variant_new_object_path(MENU_PATH);
    if (g_str_has_suffix(property, "Pixmap"))
        return no_pictures();
    if (g_str_equal(property, "ToolTip")) {
        g_autofree char *head = title();
        text = about();
        return g_variant_new("(s@a(iiay)ss)", "", no_pictures(), head, text);
    }
    text = g_str_equal(property, "Category")        ? g_strdup("ApplicationStatus")
           : g_str_equal(property, "Id")            ? g_strdup(app_icon())
           : g_str_equal(property, "Title")         ? title()
           : g_str_equal(property, "Status")        ? g_strdup("Active")
           : g_str_equal(property, "IconName")      ? icon_name()
           : g_str_equal(property, "IconThemePath") ? icon_folder()
                                                    : g_strdup("");
    return g_variant_new_string(text);
}

static void item_call(GDBusConnection *c, const char *sender, const char *path,
                      const char *interface, const char *method, GVariant *args,
                      GDBusMethodInvocation *call, gpointer data)
{
    g_dbus_method_invocation_return_value(call, NULL);
    if (g_str_equal(method, "ProvideXdgActivationToken")) {
        const char *token;
        g_variant_get(args, "(&s)", &token);
        front_token(token);         /* comes before the next one */
    } else if (g_str_equal(method, "Activate")) {
        /* A question must not stay behind alone. */
        if (background_is_on() || !front_has_focus() || front_has_dialogs() ||
            !background_to_tray())
            app_show();
    } else if (g_str_equal(method, "ContextMenu")) {
        app_show();                 /* this desktop cannot show the menu */
    }
}

/* ---- on the bus ---------------------------------------------------------------------------- */

static const char interfaces[] =
    "<node><interface name='" ITEM "'>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='OverlayIconName' type='s' access='read'/>"
    "<property name='OverlayIconPixmap' type='a(iiay)' access='read'/>"
    "<property name='AttentionIconName' type='s' access='read'/>"
    "<property name='AttentionIconPixmap' type='a(iiay)' access='read'/>"
    "<property name='AttentionMovieName' type='s' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<property name='IconThemePath' type='s' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<method name='ContextMenu'><arg type='i'/><arg type='i'/></method>"
    "<method name='Activate'><arg type='i'/><arg type='i'/></method>"
    "<method name='SecondaryActivate'><arg type='i'/><arg type='i'/></method>"
    "<method name='Scroll'><arg type='i'/><arg type='s'/></method>"
    "<method name='ProvideXdgActivationToken'><arg type='s'/></method>"
    "<signal name='NewTitle'/><signal name='NewIcon'/><signal name='NewToolTip'/>"
    "<signal name='NewStatus'><arg type='s'/></signal>"
    "</interface><interface name='" MENU "'>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i'/><arg type='i'/><arg type='as'/>"
    "<arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai'/><arg type='as'/>"
    "<arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i'/><arg type='s'/>"
    "<arg type='v' direction='out'/></method>"
    "<method name='Event'><arg type='i'/><arg type='s'/><arg type='v'/><arg type='u'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)'/><arg type='ai' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i'/><arg type='b' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai'/><arg type='ai' direction='out'/>"
    "<arg type='ai' direction='out'/></method>"
    "<signal name='ItemsPropertiesUpdated'><arg type='a(ia{sv})'/><arg type='a(ias)'/></signal>"
    "<signal name='LayoutUpdated'><arg type='u'/><arg type='i'/></signal>"
    "<signal name='ItemActivationRequested'><arg type='i'/><arg type='u'/></signal>"
    "</interface></node>";

static void emit(const char *path, const char *interface, const char *signal, GVariant *args)
{
    g_dbus_connection_emit_signal(bus, NULL, path, interface, signal, args, NULL);
}

static void registered(GObject *src, GAsyncResult *res, gpointer which)
{
    g_autoptr(GVariant) r =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
    shown = r && name == GPOINTER_TO_UINT(which);
    if (shown && !host)
        ask_for_host();             /* not all desktops say so when that changes */
}

static void got_name(GDBusConnection *c, const char *own, gpointer data)
{
    if (watcher)
        g_dbus_connection_call(bus, WATCHER, WATCHER_PATH, WATCHER,
                               "RegisterStatusNotifierItem", g_variant_new("(s)", own), NULL,
                               G_DBUS_CALL_FLAGS_NONE, -1, NULL, registered,
                               GUINT_TO_POINTER(name));
}

/* It has a name of its own on the bus, and desktops notice when that is gone. */
static void take_away(void)
{
    if (name)
        g_bus_unown_name(name);
    if (item_object)
        g_dbus_connection_unregister_object(bus, item_object);
    if (menu_object)
        g_dbus_connection_unregister_object(bus, menu_object);
    name = item_object = menu_object = 0;
    shown = false;
}

static void put_there(void)
{
    static const GDBusInterfaceVTable item = {item_call, item_property, NULL, {0}};
    static const GDBusInterfaceVTable menu = {menu_call, menu_property, NULL, {0}};
    static GDBusNodeInfo *info;
    static int n;
    g_autofree char *own = g_strdup_printf(ITEM "-%d-%d", (int)getpid(), ++n);
    if (!info)
        info = g_dbus_node_info_new_for_xml(interfaces, NULL);
    item_object = g_dbus_connection_register_object(bus, ITEM_PATH, info->interfaces[0], &item,
                                                    NULL, NULL, NULL);
    menu_object = g_dbus_connection_register_object(bus, MENU_PATH, info->interfaces[1], &menu,
                                                    NULL, NULL, NULL);
    name = g_bus_own_name_on_connection(bus, own, G_BUS_NAME_OWNER_FLAGS_NONE, got_name, NULL,
                                        NULL, NULL);
}

/* ---- whatever has changed -------------------------------------------------------------------- */

static gboolean refresh(gpointer data)
{
    static char *icon, *text;       /* as the desktop knows them */
    soon = 0;
    if (!settings.tray || !watcher) {
        take_away();
        return G_SOURCE_REMOVE;
    }
    GArray *now = entries_now();
    const bool other = !same_entries(entries, now);
    if (entries)
        g_array_unref(entries);
    entries = now;
    if (!name) {
        put_there();
        return G_SOURCE_REMOVE;
    }
    char *new_icon = icon_name(), *new_text = about();
    if (g_strcmp0(icon, new_icon))
        emit(ITEM_PATH, ITEM, "NewIcon", NULL);
    if (g_strcmp0(text, new_text))
        emit(ITEM_PATH, ITEM, "NewToolTip", NULL);
    if (other)
        emit(MENU_PATH, MENU, "LayoutUpdated", g_variant_new("(ui)", ++revision, 0));
    g_free(icon);
    g_free(text);
    icon = new_icon;
    text = new_text;
    return G_SOURCE_REMOVE;
}

void tray_refresh(void)
{
    if (bus && !soon)
        soon = g_idle_add(refresh, NULL);
}

void tray_progress(int now)
{
    percent = now;
    tray_refresh();
}

const char *const tray_looks[] = {"None", "In colour", "One colour, like the panel",
                                  "One colour, white", "One colour, black", NULL};

const char *tray_about(void)
{
    return watcher && host
               ? "Shows whether a vault is open. With its menu you can lock them."
               : "This desktop has no place for such icons. In GNOME, the extension "
                 "“AppIndicator and KStatusNotifierItem Support” adds one.";
}

bool tray_is_there(void)
{
    return settings.tray && shown && host;
}

bool tray_has_place(void)
{
    return seen;
}

/* ---- the place for such icons -------------------------------------------------------------- */

/* The settings tell whether there is one. */
static void set_host(bool now)
{
    const bool other = host != now;
    host = now;
    seen = seen || now;
    if (other)
        front_settings_changed();
}

static void got_host(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GVariant) r =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
    g_autoptr(GVariant) v = NULL;
    if (r)
        g_variant_get(r, "(v)", &v);
    set_host(v && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v));
}

static void ask_for_host(void)
{
    g_dbus_connection_call(bus, WATCHER, WATCHER_PATH, "org.freedesktop.DBus.Properties", "Get",
                           g_variant_new("(ss)", WATCHER, "IsStatusNotifierHostRegistered"),
                           G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, got_host,
                           NULL);
}

static void host_changed(GDBusConnection *c, const char *sender, const char *path,
                         const char *interface, const char *signal, GVariant *args,
                         gpointer data)
{
    ask_for_host();
}

static void appeared(GDBusConnection *c, const char *service, const char *owner, gpointer data)
{
    watcher = true;
    take_away();                    /* the one before has gone, and its list as well */
    ask_for_host();
    tray_refresh();
}

static void vanished(GDBusConnection *c, const char *service, gpointer data)
{
    watcher = false;
    set_host(false);
    tray_refresh();
}

static void list_changed(GListModel *m, guint at, guint removed, guint added, gpointer data)
{
    tray_refresh();
}

void tray_init(void)
{
    bus = g_application_get_dbus_connection(g_application_get_default());
    if (!bus)
        return;
    g_bus_watch_name_on_connection(bus, WATCHER, G_BUS_NAME_WATCHER_FLAGS_NONE, appeared,
                                   vanished, NULL, NULL);
    for (int i = 0; i < 2; i++)
        g_dbus_connection_signal_subscribe(
            bus, WATCHER, WATCHER,
            i ? "StatusNotifierHostUnregistered" : "StatusNotifierHostRegistered", WATCHER_PATH,
            NULL, G_DBUS_SIGNAL_FLAGS_NONE, host_changed, NULL, NULL);
    g_signal_connect(vaults(), "items-changed", G_CALLBACK(list_changed), NULL);
}
