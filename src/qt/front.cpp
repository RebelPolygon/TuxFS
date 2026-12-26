/* TuxFS - what the shared part wants from the Qt front end, as far as it is not in the files
 * for dialogs, forms and pictures.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <fcntl.h>
#include <gio/gunixfdlist.h>
#include <unistd.h>

#include "ui.h"

/* ---- the window ------------------------------------------------------------------------ */

void front_show(void)
{
    win->setWindowState(win->windowState() & ~Qt::WindowMinimized);
    win->show();
    win->raise();
    win->activateWindow();
}

void front_token(const char *token)
{
    qputenv("XDG_ACTIVATION_TOKEN", token);     /* Qt looks there */
}

void front_prefs(void)
{
    prefs_show();
}

void front_hide(void)
{
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->isVisible() && !w->isModal() && dynamic_cast<QDialog *>(w))
            w->close();
    if (qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"))
        win->activateWindow();      /* the desktop waits until this is used */
    win->saveSize();
    win->hide();
}

void front_progress(int percent)
{
    if (win)
        win->setWindowTitle(percent < 0 ? QStringLiteral("TuxFS")
                                        : QStringLiteral("%1 % – TuxFS").arg(percent));
}

bool front_has_focus(void)
{
    return QGuiApplication::applicationState() == Qt::ApplicationActive;
}

void front_settings_changed(void)
{
    for (Page *p : win->pages(nullptr))
        p->settingsChanged();
    win->showCurrent();
    prefs_refresh();
}

void front_toast(const char *text)
{
    if (win)
        win->toast(text);
    else
        g_printerr("tuxfs: %s\n", text);
}

/* ---- other programs -------------------------------------------------------------------- */

#define PORTAL "org.freedesktop.portal.Desktop"

static void not_started(const char *why)
{
    toast("No program could be started: %s", why);
}

static void open_usual(const QByteArray &path)
{
    const QUrl url = QUrl::fromLocalFile(QFile::decodeName(path));
    const bool wayland = QGuiApplication::platformName().startsWith("wayland");
    g_autoptr(GError) e = nullptr;
    /* On Wayland only Qt's way lets the other program's window come to the front. Elsewhere it
     * is the second choice: with an unknown desktop, it can end in a web browser. */
    if (!(wayland && QDesktopServices::openUrl(url)) &&
        !g_app_info_launch_default_for_uri(url.toEncoded(), nullptr, &e) &&
        (wayland || !QDesktopServices::openUrl(url)))
        not_started(e->message);
}

static QIcon program_icon(GAppInfo *app)
{
    GIcon *g = g_app_info_get_icon(app);
    g_autofree char *name = g ? g_icon_to_string(g) : nullptr;
    return !name ? QIcon() : *name == '/' ? QIcon(name) : QIcon::fromTheme(name);
}

/* For desktops without the portal. */
static void choose_program(const QByteArray &path)
{
    g_autofree char *type = g_content_type_guess(path.constData(), nullptr, 0, nullptr);
    GList *all = g_app_info_get_all_for_type(type);
    if (!all)
        all = g_app_info_get_all();
    auto *list = new QListWidget;
    QList<Ref<GAppInfo>> apps;
    for (GList *l = all; l; l = l->next) {
        auto *app = (GAppInfo *)l->data;
        if (!g_app_info_should_show(app))
            continue;
        apps << Ref<GAppInfo>(app);
        new QListWidgetItem(program_icon(app), g_app_info_get_display_name(app), list);
    }
    g_list_free_full(all, g_object_unref);
    list->setAccessibleName("Programs");
    list->setCurrentRow(0);
    auto *d = new Dialog("Open with", {}, {"Cancel", "Open"}, [=](int response) {
        if (response != 1 || list->currentRow() < 0)
            return;
        g_autoptr(GFile) file = g_file_new_for_path(path.constData());
        g_autoptr(GError) e = nullptr;
        GList one = {file, nullptr, nullptr};
        if (!g_app_info_launch(apps[list->currentRow()], &one, nullptr, &e))
            not_started(e->message);
    });
    d->add(list);
    QObject::connect(list, &QListWidget::itemActivated, d, [d] {
        d->findChildren<QPushButton *>().last()->click();
    });
    list->setFocus();
    d->open();
}

/* A file for which the desktop lets the user choose a program. */
struct Offer {
    QByteArray    path;
    guint         watch;            /* for its answer; goes along with this */
    QElapsedTimer began;
};

static void offer_failed(GDBusConnection *bus, const Offer *o)
{
    const QByteArray path = o->path;
    g_dbus_connection_signal_unsubscribe(bus, o->watch);
    choose_program(path);
}

static void portal_asked(GObject *src, GAsyncResult *res, gpointer offer)
{
    GDBusConnection *bus = G_DBUS_CONNECTION(src);
    g_autoptr(GVariant) r =
        g_dbus_connection_call_with_unix_fd_list_finish(bus, nullptr, res, nullptr);
    if (!r)
        offer_failed(bus, (Offer *)offer);
}

static void portal_answered(GDBusConnection *bus, const char *, const char *, const char *,
                            const char *, GVariant *args, gpointer offer)
{
    guint32 response = 0;
    g_variant_get_child(args, 0, "u", &response);
    if (portal_failed(response, ((Offer *)offer)->began))
        offer_failed(bus, (Offer *)offer);
    else
        g_dbus_connection_signal_unsubscribe(bus, ((Offer *)offer)->watch);
}

static void open_chosen(const QByteArray &path, bool writable)
{
    GDBusConnection *bus = g_application_get_dbus_connection(g_application_get_default());
    int fd = writable ? open(path.constData(), O_RDWR | O_CLOEXEC) : -1;
    if (fd < 0)
        fd = open(path.constData(), O_RDONLY | O_CLOEXEC);
    if (!bus || fd < 0) {
        if (fd >= 0)
            close(fd);
        choose_program(path);
        return;
    }
    g_autoptr(GUnixFDList) fds = g_unix_fd_list_new_from_array(&fd, 1);     /* takes it */
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "ask", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&options, "{sv}", "writable", g_variant_new_boolean(writable));
    QByteArray token;
    const QByteArray request = portal_request(bus, &token);
    g_variant_builder_add(&options, "{sv}", "handle_token", g_variant_new_string(token));
    auto *offer = new Offer{path, 0, {}};
    offer->began.start();
    offer->watch = g_dbus_connection_signal_subscribe(
        bus, PORTAL, "org.freedesktop.portal.Request", "Response", request, nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE, portal_answered, offer, [](gpointer o) { delete (Offer *)o; });
    g_dbus_connection_call_with_unix_fd_list(
        bus, PORTAL, "/org/freedesktop/portal/desktop", "org.freedesktop.portal.OpenURI",
        "OpenFile", g_variant_new("(sha{sv})", "", 0, &options), G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE, 10000, fds, nullptr, portal_asked, offer);
}

static void shown(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autofree char *path = (char *)data;
    g_autofree char *folder = g_path_get_dirname(path);
    g_autoptr(GVariant) r =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr);
    if (!r)
        open_usual(folder);
}

static void show_in_files(const QByteArray &path)
{
    GDBusConnection *bus = g_application_get_dbus_connection(g_application_get_default());
    g_autofree char *uri = g_filename_to_uri(path.constData(), nullptr, nullptr);
    const char *uris[] = {uri, nullptr};
    if (bus)
        g_dbus_connection_call(
            bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
            "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(^ass)", uris, ""),
            nullptr, G_DBUS_CALL_FLAGS_NONE, 10000, nullptr, shown,
            g_strdup(path.constData()));
    else
        open_usual(QFile::encodeName(QFileInfo(QFile::decodeName(path)).path()));
}

void front_launch(const char *path, LaunchHow how, bool writable)
{
    if (how == LAUNCH_OPEN)
        open_usual(path);
    else if (how == LAUNCH_CHOOSE)
        open_chosen(path, writable);
    else
        show_in_files(path);
}

/* ---- vaults ---------------------------------------------------------------------------- */

void front_select(TfVault *tv)
{
    win->select(tv);
}

void front_retry(TfVault *tv, VaultOpenFlags flags)
{
    if (win->pages(tv).isEmpty())
        win->select(tv);
    for (Page *p : win->pages(tv))
        p->retry(flags);
}

void front_vault_locked(const Vault *vault)
{
    clipboard_forget(vault);
    Dialog::dismiss(vault);
    QPixmapCache::clear();
}

/* ---- texts that are not saved ---------------------------------------------------------- */

static QList<Page *> unsaved_texts(TfVault *tv)
{
    QList<Page *> found;
    for (Page *p : win ? win->pages(tv) : QList<Page *>())
        if (p->unsaved())
            found << p;
    return found;
}

static char *in_a_row(const QStringList &names)
{
    QStringList quoted;
    for (const QString &n : names)
        quoted << QStringLiteral("“%1”").arg(n);
    const QString last = quoted.takeLast();
    return g_strdup((quoted.isEmpty() ? last : quoted.join(", ") + " and " + last)
                        .toUtf8().constData());
}

bool front_unsaved(TfVault *tv)
{
    return !unsaved_texts(tv).isEmpty();
}

char *front_unsaved_name(TfVault *tv)
{
    QStringList names;
    for (const Page *p : unsaved_texts(tv))
        names << name_of(p->path.constData());
    return in_a_row(names.isEmpty() ? QStringList("") : names);
}

/* One after the other, as each may have a question. */
void front_save(TfVault *tv, SavedFunc func, gpointer data)
{
    const QList<Page *> left = unsaved_texts(tv);
    if (left.isEmpty()) {
        func(true, data);
        return;
    }
    left[0]->save([v = Ref<TfVault>(tv), func, data](bool ok) {
        if (ok)
            front_save(v, func, data);
        else
            func(false, data);
    });
}

bool front_rescue(TfVault *tv, char **kept)
{
    QStringList names;
    bool all = true;
    for (Page *p : unsaved_texts(tv)) {
        const QString name = p->rescue();
        all = all && !name.isEmpty();
        if (!name.isEmpty())
            names << name;
    }
    *kept = names.isEmpty() ? nullptr : in_a_row(names);
    return all;
}
