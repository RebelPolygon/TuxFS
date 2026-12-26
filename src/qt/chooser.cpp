/* TuxFS - choosing files and folders.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The desktop has the best dialog for this, as it knows the places of its user. Where KDE or
 * LXQt came with this copy of Qt, that is the one Qt shows. Elsewhere, and for a bundle, the
 * desktop is asked for it by way of its portal. If it has none, there is Qt's own one. */
#include "ui.h"

#define PORTAL  "org.freedesktop.portal.Desktop"
#define CHOOSER "org.freedesktop.portal.FileChooser"
#define REQUEST "org.freedesktop.portal.Request"

struct Wish {
    QFileDialog::FileMode mode;
    QString               title, accept, save_as;
    QStringList           filters;              /* "Text files (*.txt *.md)" */
    PathsFunc             func;
};

static QString &last_folder()
{
    static QString last = QDir::homePath();
    return last;
}

static void chosen(const Wish &w, const QStringList &paths)
{
    if (!paths.isEmpty())
        /* The next one is hardly in a vault that was just added. */
        last_folder() = w.mode == QFileDialog::Directory &&
                                vault_detect(QFile::encodeName(paths[0])) == VAULT_UNKNOWN
                            ? paths[0] : QFileInfo(paths[0]).path();
    w.func(paths);
}

/* ---- Qt's dialog ----------------------------------------------------------------------- */

/* It writes down which folders it was in. Of those in a mounted vault, even the names are not
 * for the disk. */
static void forget_mounted()
{
    QSettings s(QSettings::UserScope, "QtProject");
    for (const char *key : {"FileDialog/history", "FileDialog/lastVisited"}) {
        const QStringList before = s.value(key).toStringList();
        QStringList kept = before;
        for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
            g_autoptr(TfVault) tv = TF_VAULT(g_list_model_get_item(vaults(), i));
            const QByteArray folder = tv->mount ? mount_folder(tv->mount) : "";
            const QString inside = QUrl::fromLocalFile(QFile::decodeName(folder)).toString();
            kept.removeIf([&](const QString &url) {
                return !folder.isEmpty() && url.startsWith(inside);
            });
        }
        if (kept != before)
            s.setValue(key, kept);
    }
}

static void ask_qt(QWidget *parent, const Wish &w)
{
    auto *d = new QFileDialog(parent, w.title, last_folder());
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setFileMode(w.mode);
    d->setOption(QFileDialog::ShowDirsOnly, w.mode == QFileDialog::Directory);
    d->setSupportedSchemes({"file"});
    if (!w.filters.isEmpty())
        d->setNameFilters(w.filters);
    if (!w.accept.isEmpty())
        d->setLabelText(QFileDialog::Accept, w.accept);
    if (!w.save_as.isEmpty()) {
        d->setAcceptMode(QFileDialog::AcceptSave);
        d->selectFile(w.save_as);
    }
    QObject::connect(d, &QDialog::finished, d, [d, w](int result) {
        chosen(w, result ? d->selectedFiles() : QStringList());
    });
    QObject::connect(d, &QObject::destroyed, forget_mounted);
    d->open();
}

/* ---- that of the desktop --------------------------------------------------------------- */

/* Belongs to the window that asks, and goes with it. */
class Asked : public QObject {
public:
    Asked(QWidget *parent, const Wish &w, GDBusConnection *bus);    /* takes a reference */
    ~Asked() override;
    static bool possible;
    static QPointer<Asked> open;                /* only one at a time: there is no telling
                                                 * which would be in front */
private:
    void send();
    void over(const QStringList &paths);
    void giveUp();                              /* Qt has to do it */
    static GVariant *options(const Wish &w, const QByteArray &token);
    static void sent(GObject *src, GAsyncResult *res, gpointer data);
    static void answered(GDBusConnection *, const char *, const char *, const char *,
                         const char *, GVariant *args, gpointer data);
    const Wish       wish;
    GDBusConnection *bus;
    QByteArray       request;                   /* its path on the bus */
    QElapsedTimer    began;
    guint            watch = 0;
};

bool Asked::possible = true;
QPointer<Asked> Asked::open;

Asked::Asked(QWidget *parent, const Wish &w, GDBusConnection *b)
    : QObject(parent), wish(w), bus((GDBusConnection *)g_object_ref(b))
{
    if (open)
        open->over({});
    open = this;
    send();
}

Asked::~Asked()
{
    if (watch) {
        g_dbus_connection_signal_unsubscribe(bus, watch);
        g_dbus_connection_call(bus, PORTAL, request, REQUEST, "Close", nullptr, nullptr,
                               G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    }
    g_clear_object(&bus);
}

void Asked::over(const QStringList &paths)
{
    const Wish w = wish;
    open = nullptr;
    delete this;
    chosen(w, paths);
}

GVariant *Asked::options(const Wish &w, const QByteArray &token)
{
    GVariantBuilder o;
    g_variant_builder_init(&o, G_VARIANT_TYPE_VARDICT);
    const auto put = [&o](const char *key, GVariant *v) {
        g_variant_builder_add(&o, "{sv}", key, v);
    };
    put("handle_token", g_variant_new_string(token));
    put("modal", g_variant_new_boolean(TRUE));
    put("current_folder", g_variant_new_bytestring(QFile::encodeName(last_folder())));
    if (!w.accept.isEmpty())
        put("accept_label", g_variant_new_string(w.accept.toUtf8()));
    if (!w.save_as.isEmpty())
        put("current_name", g_variant_new_string(w.save_as.toUtf8()));
    if (w.mode == QFileDialog::Directory)
        put("directory", g_variant_new_boolean(TRUE));
    if (w.mode == QFileDialog::ExistingFiles)
        put("multiple", g_variant_new_boolean(TRUE));
    if (!w.filters.isEmpty()) {
        GVariantBuilder all;
        g_variant_builder_init(&all, G_VARIANT_TYPE("a(sa(us))"));
        for (const QString &f : w.filters) {
            const qsizetype at = f.lastIndexOf('(');
            GVariantBuilder patterns;
            g_variant_builder_init(&patterns, G_VARIANT_TYPE("a(us)"));
            for (const QString &p : f.mid(at + 1).chopped(1).split(' '))
                g_variant_builder_add(&patterns, "(us)", 0u, p.toUtf8().constData());
            g_variant_builder_add(&all, "(sa(us))", f.left(at).trimmed().toUtf8().constData(),
                                  &patterns);
        }
        put("filters", g_variant_builder_end(&all));
    }
    return g_variant_builder_end(&o);
}

QByteArray portal_request(GDBusConnection *bus, QByteArray *token)
{
    static int count;
    *token = "tuxfs" + QByteArray::number(++count);
    return "/org/freedesktop/portal/desktop/request/" +
           QByteArray(g_dbus_connection_get_unique_name(bus) + 1).replace('.', '_') + "/" +
           *token;
}

bool portal_failed(guint response, const QElapsedTimer &since)
{
    return response && since.elapsed() < 600;
}

void Asked::send()
{
    QByteArray token;
    began.start();
    const auto *parent = static_cast<const QWidget *>(QObject::parent());
    /* On Wayland there is no such name for a window. */
    const QByteArray window = QGuiApplication::platformName() == "xcb"
                                  ? "x11:" + QByteArray::number(parent->winId(), 16) : "";
    request = portal_request(bus, &token);
    watch = g_dbus_connection_signal_subscribe(bus, PORTAL, REQUEST, "Response", request,
                                               nullptr, G_DBUS_SIGNAL_FLAGS_NONE, answered, this,
                                               nullptr);
    g_dbus_connection_call(bus, PORTAL, "/org/freedesktop/portal/desktop", CHOOSER,
                           wish.save_as.isEmpty() ? "OpenFile" : "SaveFile",
                           g_variant_new("(ss@a{sv})", window.constData(),
                                         wish.title.toUtf8().constData(), options(wish, token)),
                           nullptr, G_DBUS_CALL_FLAGS_NONE, 8000, nullptr, sent,
                           new QPointer<Asked>(this));
}

void Asked::giveUp()
{
    auto *parent = static_cast<QWidget *>(QObject::parent());
    const Wish w = wish;
    possible = false;
    delete this;
    ask_qt(parent, w);
}

void Asked::sent(GObject *src, GAsyncResult *res, gpointer data)
{
    const std::unique_ptr<QPointer<Asked>> a((QPointer<Asked> *)data);
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res,
                                                              nullptr);
    if (!reply && *a)
        (*a)->giveUp();
}

void Asked::answered(GDBusConnection *, const char *, const char *, const char *, const char *,
                     GVariant *args, gpointer data)
{
    auto *a = (Asked *)data;
    g_autoptr(GVariant) results = nullptr;
    g_autofree const char **uris = nullptr;
    guint32 response = 2;
    QStringList paths;
    if (g_variant_is_of_type(args, G_VARIANT_TYPE("(ua{sv})")))
        g_variant_get(args, "(u@a{sv})", &response, &results);
    if (response == 0 && results)
        g_variant_lookup(results, "uris", "^a&s", &uris);
    for (const char **u = uris; u && *u; u++) {
        g_autofree char *path = g_filename_from_uri(*u, nullptr, nullptr);
        if (path)
            paths += QFile::decodeName(path);
    }
    g_dbus_connection_signal_unsubscribe(a->bus, std::exchange(a->watch, 0));
    if (portal_failed(response, a->began))
        a->giveUp();
    else
        a->over(paths);
}

/* ---------------------------------------------------------------------------------------- */

static bool with_qt()
{
    static const QByteArray desktop = qgetenv("XDG_CURRENT_DESKTOP");
    return !qEnvironmentVariableIsSet("TUXFS_BUNDLE") &&
           (desktop.contains("KDE") || desktop.contains("LXQt"));
}

/* A desktop that starts its portal only now, or has none, should not keep anybody waiting
 * later. */
void chooser_prepare()
{
    g_autoptr(GDBusConnection) bus = with_qt() ? nullptr
                                     : g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus)
        return;
    g_dbus_connection_call(
        bus, PORTAL, "/org/freedesktop/portal/desktop", "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", CHOOSER, "version"), nullptr, G_DBUS_CALL_FLAGS_NONE, 20000, nullptr,
        [](GObject *src, GAsyncResult *res, gpointer) {
            g_autoptr(GVariant) version = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src),
                                                                        res, nullptr);
            if (!version)
                Asked::possible = false;
        }, nullptr);
}

void choose_files(QFileDialog::FileMode mode, const QString &title, const QString &accept,
                  const QStringList &filters, PathsFunc func, const QString &save_as)
{
    const Wish w = {mode, title, accept, save_as, filters, std::move(func)};
    QWidget *parent = QApplication::activeWindow();
    if (!parent)
        parent = parent_window();
    g_autoptr(GDBusConnection) bus = with_qt() || !Asked::possible || !parent
                                         ? nullptr
                                         : g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus)
        new Asked(parent, w, bus);
    else
        ask_qt(parent, w);
}

bool choosing()
{
    return Asked::open;
}

static PathsFunc tell_path(ChosenFunc func, gpointer data)
{
    return [=](const QStringList &paths) {
        const QByteArray path = paths.isEmpty() ? QByteArray() : QFile::encodeName(paths[0]);
        func(paths.isEmpty() ? nullptr : path.constData(), data);
    };
}

void front_choose_folder(const char *title, const char *button, ChosenFunc func,
                         gpointer data)
{
    choose_files(QFileDialog::Directory, title, button, {}, tell_path(func, data));
}

void front_choose_new_file(const char *title, const char *name, ChosenFunc func,
                           gpointer data)
{
    choose_files(QFileDialog::AnyFile, title, {}, {}, tell_path(func, data), name);
}
