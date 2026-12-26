/* TuxFS - how the desktop knows this program, if no package has installed it.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * On Wayland a window cannot bring its icon along: the desktop looks for a launcher entry
 * that belongs to it. An AppImage or a portable copy has none. So the user can have one made
 * for an AppImage. And for KDE, which also takes the path of an entry anywhere, there is
 * one in memory: it leaves nothing on the disk. */
#include <errno.h>
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"

#define GROUP G_KEY_FILE_DESKTOP_GROUP
#define OURS  "X-TuxFS-AppImage"

/* As the Desktop Entry Specification wants arguments in "Exec". */
static char *quoted(const char *arg)
{
    GString *s = g_string_new("\"");
    for (; *arg; arg++) {
        if (strchr("\"`$\\", *arg))
            g_string_append_c(s, '\\');
        else if (*arg == '%')
            g_string_append_c(s, '%');
        g_string_append_c(s, *arg);
    }
    g_string_append_c(s, '"');
    return g_string_free(s, FALSE);
}

static const char *own_image(void)
{
    const char *image = g_getenv("TUXFS_BUNDLE") ? g_getenv("APPIMAGE") : NULL;
    return image && g_path_is_absolute(image) && !portable_home() ? image : NULL;
}

char *app_command(void)
{
    if (portable_home())
        return NULL;
    if (g_getenv("TUXFS_BUNDLE"))
        return own_image() ? quoted(own_image()) : NULL;
    g_autofree char *self = g_file_read_link("/proc/self/exe", NULL);
    if (!self)
        return NULL;
    g_autofree char *name = g_path_get_basename(self), *found = g_find_program_in_path(name);
    g_autofree char *real = found ? realpath(found, NULL) : NULL;
    return real && g_str_equal(self, real) ? g_steal_pointer(&name) : quoted(self);
}

/* ---- one in memory ---------------------------------------------------------------------- */

static char *window_id;
static bool taken_out;              /* the one in the menu, which GLib may not know yet */

const char *app_window_id(const void *png, gsize len)
{
    static GBytes *image;
    const char *desktop = g_getenv("XDG_CURRENT_DESKTOP");
    g_autofree char *file = g_strconcat(app_icon(), ".desktop", NULL);
    g_autofree char *entry = NULL, *icon = NULL, *picture = NULL;
    if (!image)
        image = g_bytes_new(png, len);
    if (window_id)
        return window_id;
    window_id = g_strdup(app_icon());
    g_autoptr(GDesktopAppInfo) known = taken_out ? NULL : g_desktop_app_info_new(file);
    if (known || !desktop || !strstr(desktop, "KDE") || !g_getenv("XDG_RUNTIME_DIR"))
        return window_id;
    entry = run_path(file);
    picture = g_strconcat(app_icon(), ".png", NULL);
    icon = run_path(picture);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, GROUP, "Type", "Application");
    g_key_file_set_string(kf, GROUP, "Name", "TuxFS");
    g_key_file_set_string(kf, GROUP, "Icon", icon);
    g_key_file_set_boolean(kf, GROUP, "NoDisplay", TRUE);
    if (g_file_set_contents(icon, g_bytes_get_data(image, NULL),
                            (gssize)g_bytes_get_size(image), NULL) &&
        g_key_file_save_to_file(kf, entry, NULL)) {
        g_free(window_id);
        window_id = g_strndup(entry, strlen(entry) - strlen(".desktop"));
    }
    return window_id;
}

/* ---- one in the applications menu ----------------------------------------------------------- */

static char *in_data(const char *folder, const char *ending)
{
    g_autofree char *name = g_strconcat(app_icon(), ending, NULL);
    return g_build_filename(g_get_user_data_dir(), folder, name, NULL);
}

/* What the AppImage has inside, for being installed by a package. */
static char *in_image(const char *folder, const char *ending)
{
    const char *top = g_getenv("APPDIR");
    g_autofree char *name = g_strconcat(app_icon(), ending, NULL);
    return g_build_filename(top ? top : "/", "usr/share", folder, name, NULL);
}

bool launcher_possible(void)
{
    g_autofree char *entry = in_image("applications", ".desktop");
    return own_image() && g_file_test(entry, G_FILE_TEST_EXISTS);
}

/* The one that is there, if it was made here. */
static GKeyFile *load(void)
{
    g_autofree char *path = in_data("applications", ".desktop");
    g_autoptr(GKeyFile) kf = g_key_file_new();
    return g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_TRANSLATIONS, NULL) &&
                   g_key_file_get_boolean(kf, GROUP, OURS, NULL) ? g_steal_pointer(&kf) : NULL;
}

bool launcher_get(void)
{
    g_autoptr(GKeyFile) kf = load();
    return kf != NULL;
}

/* Lists that some desktops make of such files. */
static void update_lists(void)
{
    static const char *const tools[][2] = {{"update-desktop-database", "applications"},
                                           {"update-mime-database", "mime"}};
    for (guint i = 0; i < G_N_ELEMENTS(tools); i++) {
        g_autofree char *folder = g_build_filename(g_get_user_data_dir(), tools[i][1], NULL);
        char *argv[] = {(char *)tools[i][0], folder, NULL};
        g_spawn_async(NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                          G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL);
    }
}

static bool copy_file(const char *from, const char *to, GError **error)
{
    g_autofree char *folder = g_path_get_dirname(to), *data = NULL;
    gsize len;
    g_mkdir_with_parents(folder, 0755);
    return g_file_get_contents(from, &data, &len, error) &&
           g_file_set_contents(to, data, (gssize)len, error);
}

/* With the usual size of icons as its folder. */
#define ICONS "icons/hicolor/256x256/apps"

static bool write_entry(GError **error)
{
    g_autofree char *from = in_image("applications", ".desktop");
    g_autofree char *to = in_data("applications", ".desktop");
    g_autofree char *folder = g_path_get_dirname(to), *command = app_command();
    g_autofree char *open = g_strconcat(command, " %F", NULL);
    g_autofree char *create = g_strconcat(command, " --create", NULL);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, from, G_KEY_FILE_KEEP_TRANSLATIONS, error))
        return false;
    g_key_file_set_string(kf, GROUP, "Exec", open);
    /* Once the AppImage is deleted, desktops do not show the entry any more. */
    g_key_file_set_string(kf, GROUP, "TryExec", own_image());
    g_key_file_set_boolean(kf, GROUP, OURS, TRUE);
    if (g_key_file_has_group(kf, "Desktop Action create"))
        g_key_file_set_string(kf, "Desktop Action create", "Exec", create);
    g_mkdir_with_parents(folder, 0755);
    return g_key_file_save_to_file(kf, to, error);
}

bool launcher_set(bool on, GError **error)
{
    g_autofree char *entry = in_data("applications", ".desktop");
    g_autofree char *icon = in_data(ICONS, ".png"), *types = in_data("mime/packages", ".xml");
    if (!launcher_possible()) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "This copy of TuxFS is not an AppImage");
        return false;
    }
    if (on) {
        const char *top = g_getenv("APPDIR");
        g_autofree char *picture = g_strconcat(app_icon(), ".png", NULL);
        g_autofree char *own_icon = g_build_filename(top, picture, NULL);
        g_autofree char *own_types = in_image("mime/packages", ".xml");
        if (!copy_file(own_icon, icon, error) || !copy_file(own_types, types, error) ||
            !write_entry(error))
            return false;
    } else {
        for (int i = 0; i < 3; i++) {
            const char *path = i == 0 ? entry : i == 1 ? icon : types;
            if (g_unlink(path) && errno != ENOENT) {
                g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(errno),
                                    g_strerror(errno));
                return false;
            }
        }
        g_clear_pointer(&window_id, g_free);        /* it needs another one now */
    }
    taken_out = !on;
    update_lists();
    return true;
}

/* An AppImage may have been moved, or replaced by a newer one with another name. */
void launcher_refresh(void)
{
    g_autoptr(GKeyFile) kf = launcher_possible() ? load() : NULL;
    if (!kf)
        return;
    g_autofree char *there = g_key_file_get_string(kf, GROUP, "TryExec", NULL);
    if (g_strcmp0(there, own_image()) && !(there && g_file_test(there, G_FILE_TEST_EXISTS)))
        write_entry(NULL);
}
