/* TuxFS - settings.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <glib/gstdio.h>
#include <stddef.h>

#include "app.h"

Settings settings;

typedef enum { T_BOOL, T_INT, T_STRING } FieldType;

static const struct {
    const char *key;
    FieldType   type;
    size_t      offset;
    int         def, min, max;
} fields[] = {
#define F_BOOL(name, def) {#name, T_BOOL, offsetof(Settings, name), def, 0, 1}
#define F_INT(name, def, min, max) {#name, T_INT, offsetof(Settings, name), def, min, max}
    F_INT(theme, THEME_SYSTEM, 0, THEME_BLACK),
    F_INT(accent, 0, 0, 6),
    F_INT(sort_key, SORT_NAME, 0, SORT_DATE),
    F_BOOL(sort_descending, false),
    F_BOOL(folders_first, true),
    F_BOOL(grid, false),
    F_BOOL(folder_sizes, true),
    F_BOOL(thumbnails, true),
    F_BOOL(details, true),
    F_BOOL(search_regex, false),
    F_BOOL(wrap_text, true),
    F_INT(repeat, REPEAT_ALL, 0, REPEAT_OFF),
    F_INT(volume, 100, 0, 100),
    F_BOOL(offer_wipe, true),
    F_BOOL(allow_export, true),
    F_BOOL(allow_open_with, true),
    F_BOOL(allow_mount, true),
    F_BOOL(remove_traces, true),
    F_BOOL(allow_saved_keys, true),
    F_INT(idle_minutes, 0, 0, 1440),
    F_BOOL(lock_on_screen_lock, true),
    F_BOOL(lock_on_suspend, true),
    F_BOOL(keep_in_background, true),
    {"mount_dir", T_STRING, offsetof(Settings, mount_dir), 0, 0, 0},
    F_INT(width, 1080, 400, 20000),
    F_INT(height, 700, 300, 20000),
    F_BOOL(maximized, false),
    F_BOOL(sidebar, true),
    F_BOOL(intro_seen, false),
    F_BOOL(traces_known, false),
    F_BOOL(qt_menubar, false),
    F_INT(qt_zoom, 4, 0, 12),
    F_INT(qt_list_width, 0, 0, 4000),
};

const char *portable_home(void)
{
    const char *home = g_getenv("TUXFS_HOME");
    return home && g_path_is_absolute(home) ? home : NULL;
}

static char *own_dir(const char *usual, const char *portable)
{
    const char *home = portable_home();
    char *dir = home ? g_build_filename(home, portable, NULL)
                     : g_build_filename(usual, "tuxfs", NULL);
    g_mkdir_with_parents(dir, 0700);
    return dir;
}

char *config_path(const char *file)
{
    g_autofree char *dir = own_dir(g_get_user_config_dir(), "config");
    return g_build_filename(dir, file, NULL);
}

char *state_path(void)
{
    return own_dir(g_get_user_data_dir(), "data");
}

void settings_load(void)
{
    g_autofree char *path = config_path("settings.ini");
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, 0, NULL);
    for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
        void *p = (char *)&settings + fields[i].offset;
        g_autoptr(GError) e = NULL;
        if (fields[i].type == T_STRING) {
            char *s = g_key_file_get_string(kf, "tuxfs", fields[i].key, NULL);
            *(char **)p = s ? s : g_strdup("");
            continue;
        }
        int v = fields[i].type == T_BOOL
                    ? g_key_file_get_boolean(kf, "tuxfs", fields[i].key, &e)
                    : g_key_file_get_integer(kf, "tuxfs", fields[i].key, &e);
        if (e || v < fields[i].min || v > fields[i].max)
            v = fields[i].def;
        if (fields[i].type == T_BOOL)
            *(bool *)p = v;
        else
            *(int *)p = v;
    }
}

static guint pending;

static gboolean save_now(gpointer data)
{
    g_autofree char *path = config_path("settings.ini");
    g_autoptr(GKeyFile) kf = g_key_file_new();
    pending = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
        const void *p = (const char *)&settings + fields[i].offset;
        if (fields[i].type == T_STRING)
            g_key_file_set_string(kf, "tuxfs", fields[i].key, *(char *const *)p);
        else if (fields[i].type == T_BOOL)
            g_key_file_set_boolean(kf, "tuxfs", fields[i].key, *(const bool *)p);
        else
            g_key_file_set_integer(kf, "tuxfs", fields[i].key, *(const int *)p);
    }
    g_autoptr(GError) e = NULL;
    if (!g_key_file_save_to_file(kf, path, &e))
        g_warning("%s", e->message);
    return G_SOURCE_REMOVE;
}

void settings_save(void)
{
    if (!pending)
        pending = g_timeout_add(300, save_now, NULL);
}

void settings_save_now(void)
{
    if (pending) {
        g_source_remove(pending);
        save_now(NULL);
    }
}
