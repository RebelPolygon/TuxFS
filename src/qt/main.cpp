/* TuxFS - the Qt front end: start and end of the program, and the desktop's session.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The program is a GApplication like the one with GTK. But the main loop is Qt's, so what
 * g_application_run() does besides is done here. */
#include <gio/gunixfdlist.h>
#include <unistd.h>

#include "ui.h"

/* ---- the application ------------------------------------------------------------------- */

/* Whoever starts the program once more, or clicks on a notification, wants to see the window.
 * On Wayland that takes a token, which is handed on this way. */
struct TfQtApp {
    GApplication parent;
};
struct TfQtAppClass {
    GApplicationClass parent;
};
G_DEFINE_TYPE(TfQtApp, tf_qt_app, G_TYPE_APPLICATION)

static QByteArray own_token;

static void add_platform_data(GApplication *app, GVariantBuilder *b)
{
    if (!own_token.isEmpty())
        g_variant_builder_add(b, "{sv}", "activation-token",
                              g_variant_new_string(own_token.constData()));
}

static void before_emit(GApplication *app, GVariant *data)
{
    const char *token = nullptr;
    if (g_variant_lookup(data, "activation-token", "&s", &token) ||
        g_variant_lookup(data, "desktop-startup-id", "&s", &token))
        qputenv("XDG_ACTIVATION_TOKEN", token);     /* Qt looks there */
}

static void tf_qt_app_class_init(TfQtAppClass *c)
{
    G_APPLICATION_CLASS(c)->add_platform_data = add_platform_data;
    G_APPLICATION_CLASS(c)->before_emit = before_emit;
}

static void tf_qt_app_init(TfQtApp *app)
{
}

void front_start(GApplication *app)
{
    win = new MainWindow;
    chooser_prepare();
}

/* ---- the end, and what stands in its way ----------------------------------------------- */

static bool over;
static bool something;              /* would be lost if the user logged out now */

/* Not quit(), which would first ask all windows whether they want to close. */
void front_end(void)
{
    if (win)
        win->saveSize();
    over = true;
    QCoreApplication::exit(0);
}

static bool awake_wanted;
static int awake = -1;              /* an open file that keeps the computer from sleeping */

static void got_inhibitor(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GUnixFDList) fds = nullptr;
    g_autoptr(GVariant) r = g_dbus_connection_call_with_unix_fd_list_finish(
        G_DBUS_CONNECTION(src), &fds, res, nullptr);
    const int fd = r && fds ? g_unix_fd_list_get(fds, 0, nullptr) : -1;
    if (awake_wanted && awake < 0)
        awake = fd;
    else if (fd >= 0)
        close(fd);
}

static void got_bus(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GDBusConnection) bus = g_bus_get_finish(res, nullptr);
    if (bus && awake_wanted)
        g_dbus_connection_call_with_unix_fd_list(
            bus, "org.freedesktop.login1", "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager", "Inhibit",
            g_variant_new("(ssss)", "sleep", "TuxFS", "Files are being processed", "block"),
            G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr,
            got_inhibitor, nullptr);
}

void front_hold_session(const char *why, bool work)
{
    something = why != nullptr;
    if (work && !awake_wanted)
        g_bus_get(G_BUS_TYPE_SYSTEM, nullptr, got_bus, nullptr);
    awake_wanted = work;
    if (!work && awake >= 0) {
        close(awake);
        awake = -1;
    }
}

/* On X11, the desktop asks before it logs out. There is no way to wait for an answer here, so
 * it has to stay for now, while the user is asked what is to be done. On Wayland it closes
 * the window, which has the same effect. */
static void log_out(QSessionManager &session)
{
    if (!something || !session.allowsInteraction())
        return;
    session.cancel();
    QTimer::singleShot(0, [] {
        app_show();
        leave_at_once();            /* it asks about what would be lost */
    });
}

/* When the session ends anyway: nobody can be asked any more. */
class QuitFilter : public QObject {
protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o != qApp || e->type() != QEvent::Quit)
            return false;
        front_end();
        return true;
    }
};

/* ---- the program ----------------------------------------------------------------------- */

static int start(GApplication *app, char **argv)
{
    int status = 0;
    char **copy = g_strdupv(argv);
    G_APPLICATION_GET_CLASS(app)->local_command_line(app, &copy, &status);
    g_strfreev(copy);
    return status;
}

static void flush(GApplication *app)
{
    if (GDBusConnection *bus = g_application_get_dbus_connection(app))
        g_dbus_connection_flush_sync(bus, nullptr, nullptr);
}

int main(int argc, char **argv)
{
    app_prepare(TUXFS_APP_ID ".Qt");
    if (app_only_version(argc, argv))
        return 0;
    g_autoptr(GApplication) app = app_new(tf_qt_app_get_type());
    if (argc == 2 && (g_str_equal(argv[1], "--help") || g_str_equal(argv[1], "-h")))
        return start(app, argv);    /* needs no display */
    own_token = qgetenv("XDG_ACTIVATION_TOKEN");
    if (own_token.isEmpty())
        own_token = qgetenv("DESKTOP_STARTUP_ID");
    qunsetenv("QT_NO_GLIB");
    if (qEnvironmentVariableIsSet("TUXFS_BUNDLE"))      /* the computer's would not fit */
        QCoreApplication::setLibraryPaths({qEnvironmentVariable("QT_PLUGIN_PATH")});
    QFile picture(":/icons/app.png");
    const QByteArray png = picture.open(QFile::ReadOnly) ? picture.readAll() : QByteArray();
    QGuiApplication::setDesktopFileName(app_window_id(png.constData(), gsize(png.size())));
    QApplication qt(argc, argv);
    style_init();
    QApplication::setApplicationName("TuxFS");
    QApplication::setQuitOnLastWindowClosed(false);
    QApplication::setQuitLockEnabled(false);    /* nor when some work of KDE's is done */
    QApplication::setWindowIcon(QIcon::fromTheme(app_icon(), QIcon(":/icons/app.png")));
    QuitFilter filter;
    qt.installEventFilter(&filter);
    QObject::connect(&qt, &QGuiApplication::commitDataRequest, &filter, log_out,
                     Qt::DirectConnection);

    QTimer turn;
    const char *loop = QAbstractEventDispatcher::instance()->metaObject()->className();
    if (!strstr(loop, "Glib")) {    /* this Qt was built without it */
        QObject::connect(&turn, &QTimer::timeout, [] {
            for (int i = 0; i < 200 && g_main_context_iteration(nullptr, FALSE);)
                i++;
        });
        turn.start(10);
    }

    int status = start(app, argv);
    if (g_application_get_is_registered(app) && !g_application_get_is_remote(app)) {
        status = over ? 0 : QApplication::exec();
        /* This locks all vaults, for which the pages must still be there. */
        g_signal_emit_by_name(app, "shutdown");
        delete win;
        win = nullptr;
    }
    flush(app);
    return status;
}
