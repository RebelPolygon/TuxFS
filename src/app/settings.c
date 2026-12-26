/* TuxFS - settings.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The versions with GTK and with Qt can run at the same time and have the same settings. So
 * each only writes what was changed in its own window, and leaves the rest as it is in the
 * file. What is a rule for vaults applies in the other one at once; what is a matter of
 * looks, when it starts the next time. */
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stddef.h>
#include <sys/file.h>
#include <unistd.h>

#include "app.h"
#include "front.h"

Settings settings;

typedef enum { T_BOOL, T_INT, T_STRING } FieldType;

static const struct {
    const char *key;
    FieldType   type;
    size_t      offset;
    int         def, min, max;
    bool        rule;               /* applies in all of them at once */
} fields[] = {
#define F_BOOL(name, def) {#name, T_BOOL, offsetof(Settings, name), def, 0, 1, false}
#define F_RULE(name, def) {#name, T_BOOL, offsetof(Settings, name), def, 0, 1, true}
#define F_INT(name, def, min, max) \
    {#name, T_INT, offsetof(Settings, name), def, min, max, false}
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
    F_RULE(ask_to_wipe, false),
    F_RULE(allow_export, true),
    F_RULE(allow_open_with, true),
    F_RULE(allow_mount, true),
    F_RULE(remove_traces, true),
    F_RULE(allow_saved_keys, true),
    {"idle_minutes", T_INT, offsetof(Settings, idle_minutes), 0, 0, 1440, true},
    F_RULE(lock_on_screen_lock, true),
    F_RULE(lock_on_suspend, true),
    F_RULE(stay_for_mounted, false),
    {"tray", T_INT, offsetof(Settings, tray), TRAY_PANEL, TRAY_OFF, TRAY_BLACK, true},
    F_RULE(close_to_tray, false),
    {"mount_dir", T_STRING, offsetof(Settings, mount_dir), 0, 0, 0, true},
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

char *run_path(const char *file)
{
    g_autofree char *dir = g_build_filename(g_get_user_runtime_dir(), "tuxfs", NULL);
    g_mkdir_with_parents(dir, 0700);
    return g_build_filename(dir, file, NULL);
}

/* ---- one at a time writes to the files ------------------------------------------------- */

int config_lock(void)
{
    g_autofree char *path = config_path(".lock");
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    /* It takes the other one a moment at most. Some network drives cannot do this at all. */
    for (int i = 0; fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK && i < 100;)
        g_usleep(5000 * (gulong)MIN(++i, 4));
    return fd;
}

void config_unlock(int fd)
{
    if (fd >= 0)
        close(fd);
}

typedef struct {
    void (*changed)(void);
    guint  timer;
} Watched;

static gboolean watched_later(gpointer data)
{
    Watched *w = data;
    w->timer = 0;
    w->changed();
    return G_SOURCE_REMOVE;
}

static void watched_event(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent e,
                          gpointer data)
{
    Watched *w = data;
    if (!w->timer)
        w->timer = g_timeout_add(100, watched_later, w);
}

void config_watch(const char *file, void (*changed)(void))
{
    g_autofree char *path = config_path(file);
    g_autoptr(GFile) f = g_file_new_for_path(path);
    GFileMonitor *m = g_file_monitor_file(f, G_FILE_MONITOR_NONE, NULL, NULL);
    Watched *w = g_new0(Watched, 1);
    w->changed = changed;
    if (m)                          /* it stays until the program ends */
        g_signal_connect(m, "changed", G_CALLBACK(watched_event), w);
}

/* ---- reading and writing --------------------------------------------------------------- */

static Settings known;              /* as they were when they were last read or written here */

static void read_field(GKeyFile *kf, Settings *to, size_t i)
{
    void *p = (char *)to + fields[i].offset;
    g_autoptr(GError) e = NULL;
    if (fields[i].type == T_STRING) {
        char *s = g_key_file_get_string(kf, "tuxfs", fields[i].key, NULL);
        g_free(*(char **)p);
        *(char **)p = s ? s : g_strdup("");
        return;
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

static bool same(const Settings *a, const Settings *b, size_t i)
{
    const void *p = (const char *)a + fields[i].offset, *q = (const char *)b + fields[i].offset;
    return fields[i].type == T_STRING ? !g_strcmp0(*(char *const *)p, *(char *const *)q)
           : fields[i].type == T_BOOL ? *(const bool *)p == *(const bool *)q
                                      : *(const int *)p == *(const int *)q;
}

static void copy_field(Settings *to, const Settings *from, size_t i)
{
    void *p = (char *)to + fields[i].offset;
    const void *q = (const char *)from + fields[i].offset;
    if (fields[i].type == T_STRING) {
        char *s = g_strdup(*(char *const *)q);
        g_free(*(char **)p);
        *(char **)p = s;
    } else if (fields[i].type == T_BOOL) {
        *(bool *)p = *(const bool *)q;
    } else {
        *(int *)p = *(const int *)q;
    }
}

static bool usual(size_t i)
{
    const void *p = (const char *)&settings + fields[i].offset;
    return fields[i].type == T_STRING ? !*(char *const *)p || !**(char *const *)p
           : fields[i].type == T_BOOL ? *(const bool *)p == fields[i].def
                                      : *(const int *)p == fields[i].def;
}

static bool changed_here(void)
{
    for (size_t i = 0; i < G_N_ELEMENTS(fields); i++)
        if (!same(&settings, &known, i))
            return true;
    return false;
}

/* What was changed here goes into the file, and a rule that was changed elsewhere comes from
 * there. Whether there was such a rule. all: the file is not there or makes no sense, so it
 * gets everything, but not what is as usual: that may be something better in a later version. */
static bool merge(GKeyFile *kf, bool all, bool *ours)
{
    Settings file = {0};
    bool theirs = false;
    for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
        const void *p = (const char *)&settings + fields[i].offset;
        read_field(kf, &file, i);
        const bool changed = all ? !usual(i) : !same(&settings, &known, i);
        if (!changed && fields[i].rule && !same(&settings, &file, i)) {
            copy_field(&settings, &file, i);
            theirs = true;
        } else if (changed && fields[i].type == T_STRING) {
            g_key_file_set_string(kf, "tuxfs", fields[i].key, *(char *const *)p);
        } else if (changed && fields[i].type == T_BOOL) {
            g_key_file_set_boolean(kf, "tuxfs", fields[i].key, *(const bool *)p);
        } else if (changed) {
            g_key_file_set_integer(kf, "tuxfs", fields[i].key, *(const int *)p);
        }
        *ours = *ours || changed;
        if (!changed)               /* the rest is not in the file yet */
            copy_field(&known, &settings, i);
    }
    g_free(file.mount_dir);
    return theirs;
}

/* NULL if it cannot be read now, which says nothing about what is in it. *empty: it is not
 * there, or makes no sense. */
static GKeyFile *read_file(bool *empty, GError **error)
{
    g_autofree char *path = config_path("settings.ini"), *text = NULL;
    g_autoptr(GKeyFile) kf = g_key_file_new();
    g_autoptr(GError) e = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &text, &len, &e) &&
        !g_error_matches(e, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
        g_propagate_error(error, g_steal_pointer(&e));
        return NULL;
    }
    *empty = !len || !g_key_file_load_from_data(kf, text, len, G_KEY_FILE_KEEP_COMMENTS, NULL);
    if (*empty) {
        g_key_file_unref(kf);
        kf = g_key_file_new();
    }
    return g_steal_pointer(&kf);
}

void settings_load(void)
{
    bool empty;
    g_autoptr(GError) e = NULL;
    g_autoptr(GKeyFile) kf = read_file(&empty, &e);
    if (!kf) {
        g_warning("%s", e->message);
        kf = g_key_file_new();
    }
    for (size_t i = 0; i < G_N_ELEMENTS(fields); i++) {
        read_field(kf, &settings, i);
        copy_field(&known, &settings, i);
    }
    if (!settings.tray)             /* 1.3.1 could still store the one without the other */
        settings.close_to_tray = false;
}

/* Menus, buttons and notes depend on the rules. */
void settings_tell(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        tf_vault_changed(tv);
    }
    front_settings_changed();
    tray_refresh();
}

static guint pending;
static bool unsaved;                /* it did not work the last time */

/* told: whether anybody is there to be told about it */
static void save_now(bool told)
{
    g_autofree char *path = config_path("settings.ini");
    g_autoptr(GError) e = NULL;
    bool ours = false, theirs = false, empty = false;
    const int lock = config_lock();
    g_autoptr(GKeyFile) kf = read_file(&empty, &e);
    pending = 0;
    if (kf && (!empty || changed_here()))
        theirs = merge(kf, empty, &ours);
    if (ours)
        g_key_file_save_to_file(kf, path, &e);
    unsaved = e && changed_here();
    for (size_t i = 0; !e && i < G_N_ELEMENTS(fields); i++)
        copy_field(&known, &settings, i);
    config_unlock(lock);
    if (theirs && told)
        settings_tell();
    if (unsaved && told)
        toast("The settings could not be saved: %s", e->message);
    else if (e)
        g_warning("%s", e->message);
}

static gboolean save_later(gpointer data)
{
    save_now(true);
    return G_SOURCE_REMOVE;
}

void settings_save(void)
{
    if (!pending)
        pending = g_timeout_add(300, save_later, NULL);
}

/* The program ends. */
void settings_save_now(void)
{
    if (pending)
        g_source_remove(pending);
    if (pending || unsaved)
        save_now(false);
}

static void file_changed(void)
{
    if (pending)
        g_source_remove(pending);
    save_now(true);
}

void settings_watch(void)
{
    config_watch("settings.ini", file_changed);
}
