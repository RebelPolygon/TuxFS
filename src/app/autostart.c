/* TuxFS - starting together with the desktop.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * An entry in ~/.config/autostart, as desktops and their settings programs know it.
 * It alone says whether this is switched on, so it can be changed there as well. */
#include <errno.h>
#include <glib/gstdio.h>

#include "app.h"

#define GROUP "Desktop Entry"

static char *entry_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "autostart",
                            TUXFS_APP_ID ".desktop", NULL);
}

bool autostart_possible(void)
{
    g_autofree char *command = app_command();
    return command != NULL;
}

bool autostart_get(void)
{
    g_autofree char *path = entry_path();
    g_autoptr(GKeyFile) kf = g_key_file_new();
    return g_key_file_load_from_file(kf, path, 0, NULL) &&
           !g_key_file_get_boolean(kf, GROUP, "Hidden", NULL) &&
           (!g_key_file_has_key(kf, GROUP, "X-GNOME-Autostart-enabled", NULL) ||
            g_key_file_get_boolean(kf, GROUP, "X-GNOME-Autostart-enabled", NULL));
}

bool autostart_set(bool on, GError **error)
{
    g_autofree char *path = entry_path(), *dir = g_path_get_dirname(path);
    if (!on) {
        if (!g_unlink(path) || errno == ENOENT)
            return true;
        g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(errno),
                            g_strerror(errno));
        return false;
    }
    g_autofree char *command = app_command();
    if (!command) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "This copy of TuxFS is not installed");
        return false;
    }
    g_autofree char *exec = g_strconcat(command, " --background", NULL);
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_set_string(kf, GROUP, "Type", "Application");
    g_key_file_set_string(kf, GROUP, "Name", "TuxFS");
    g_key_file_set_string(kf, GROUP, "Comment", "Opens vaults that are marked for it");
    g_key_file_set_string(kf, GROUP, "Exec", exec);
    g_key_file_set_string(kf, GROUP, "Icon", app_icon());
    g_key_file_set_boolean(kf, GROUP, "X-GNOME-Autostart-enabled", TRUE);
    g_mkdir_with_parents(dir, 0755);
    return g_key_file_save_to_file(kf, path, error);
}

/* An AppImage may have been moved, or replaced by one with another name. */
void autostart_refresh(void)
{
    g_autofree char *path = entry_path();
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!autostart_get() || !g_key_file_load_from_file(kf, path, 0, NULL))
        return;
    g_autofree char *exec = g_key_file_get_string(kf, GROUP, "Exec", NULL);
    g_auto(GStrv) argv = NULL;
    if (exec && g_shell_parse_argv(exec, NULL, &argv, NULL)) {
        g_autofree char *found = g_find_program_in_path(argv[0]);
        if (!found)
            autostart_set(true, NULL);
    }
}
