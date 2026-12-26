/* TuxFS - one without a window, that does what it is told line by line: for tests with
 * several of them at the same time. Each answer ends with a line that is just ".".
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>

#include "nofront.h"

static GMainLoop *loop;

static void over(void)
{
    puts(".");
    fflush(stdout);
}

static TfVault *named(const char *name)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (g_str_equal(tv->name, name))
            return tv;              /* the list keeps it alive */
    }
    printf("no such vault: %s\n", name);
    exit(2);
}

static void done(TfVault *tv, GError *error, gpointer data)
{
    puts(error ? error->message : "done");
    over();
}

/* As the lists of both front ends do it. */
static void move(guint from, guint to)
{
    g_autoptr(GPtrArray) all = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++)
        g_ptr_array_add(all, g_list_model_get_item(vaults(), i));
    g_ptr_array_insert(all, (int)to, g_ptr_array_steal_index(all, from));
    g_list_store_splice(G_LIST_STORE(vaults()), 0, all->len, all->pdata, all->len);
    vaults_save();
}

static void list(void)
{
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        puts(tv->name);
    }
}

/* How long the window stands still because of it. */
static void import(TfVault *tv, const char *path)
{
    GSList one = {g_file_new_for_path(path), NULL};
    const gint64 before = g_get_monotonic_time();
    files_import(tv, &one, "/");
    puts(g_get_monotonic_time() - before < G_USEC_PER_SEC ? "at once" : "too long");
    activity_cancel(NULL);
    g_object_unref(one.data);
}

static void quit(void)
{
    printf("hidden %d times\n", nofront_hidden);
    g_main_loop_quit(loop);
}

static void setting(const char *key, const char *value)
{
    const struct { const char *name; int *number; bool *yes; } all[] = {
        {"allow_export", NULL, &settings.allow_export},
        {"ask_to_wipe", NULL, &settings.ask_to_wipe},
        {"stay_in_tray", NULL, &settings.stay_in_tray},
        {"idle_minutes", &settings.idle_minutes, NULL},
        {"sort_key", &settings.sort_key, NULL},
        {"stay_for_mounted", NULL, &settings.stay_for_mounted},
        {"tray", &settings.tray, NULL},
        {"volume", &settings.volume, NULL},
    };
    for (guint i = 0; i < G_N_ELEMENTS(all); i++) {
        if (!g_str_equal(all[i].name, key))
            continue;
        if (value && all[i].number)
            *all[i].number = atoi(value);
        else if (value)
            *all[i].yes = atoi(value);
        printf("%d\n", all[i].number ? *all[i].number : *all[i].yes);
    }
    if (value) {
        settings_save();
        settings_save_now();
        settings_tell();
    }
}

static gboolean told(GIOChannel *in, GIOCondition c, gpointer data)
{
    g_autofree char *line = NULL;
    if (g_io_channel_read_line(in, &line, NULL, NULL, NULL) != G_IO_STATUS_NORMAL) {
        g_main_loop_quit(loop);
        return G_SOURCE_REMOVE;
    }
    g_auto(GStrv) w = g_strsplit(g_strchomp(line), " ", 3);
    const char *cmd = w[0], *a = w[1], *b = a ? w[2] : NULL;
    if (g_str_equal(cmd, "unlock")) {
        tf_vault_unlock(named(a), "test", false, 0, done, NULL);
        return G_SOURCE_CONTINUE;
    }
    if (g_str_equal(cmd, "lock")) {
        tf_vault_lock(named(a), 0, done, NULL);
        return G_SOURCE_CONTINUE;
    }
    if (g_str_equal(cmd, "add"))
        vaults_add_path(a);
    else if (g_str_equal(cmd, "remove"))
        vaults_remove(named(a));
    else if (g_str_equal(cmd, "rename"))
        vault_rename_to(named(a), b);
    else if (g_str_equal(cmd, "move"))
        move((guint)atoi(a), (guint)atoi(b));
    else if (g_str_equal(cmd, "list"))
        list();
    else if (g_str_equal(cmd, "get") || g_str_equal(cmd, "set"))
        setting(a, b);
    else if (g_str_equal(cmd, "state"))
        puts(named(a)->vault ? "open" : "locked");
    else if (g_str_equal(cmd, "busy"))
        puts(named(a)->busy ? "yes" : "no");
    else if (g_str_equal(cmd, "act"))
        vault_act(named(a), b);
    else if (g_str_equal(cmd, "store"))
        puts(vault_store(named(a)->vault, b, "important", 9) ? "failed" : "done");
    else if (g_str_equal(cmd, "import"))
        import(named(a), b);
    else if (g_str_equal(cmd, "close"))
        leave_window();
    else if (g_str_equal(cmd, "hidden"))
        puts(background_is_on() ? "yes" : "no");
    else if (g_str_equal(cmd, "place")) {
        g_autofree char *base = mount_base(), *place = mount_place(base, a);
        puts(place);
    } else if (g_str_equal(cmd, "ask-to-quit")) {
        leave_all(LEAVE_QUIT);
    } else if (g_str_equal(cmd, "quit")) {
        leave_all(LEAVE_QUIT);
        return G_SOURCE_CONTINUE;
    }
    over();
    return G_SOURCE_CONTINUE;
}

/* Usage: twintool NAME [bus]. NAME: by which it is known to the others; bus: with an icon in the
 * system tray, if the settings say so */
int main(int argc, char **argv)
{
    g_autoptr(GApplication) app = NULL;
    g_autofree char *id = g_strconcat("org.tuxfs.", argv[1], NULL);
    app_prepare(id);
    g_autoptr(GIOChannel) in = g_io_channel_unix_new(0);
    loop = g_main_loop_new(NULL, FALSE);
    settings_load();
    vaults_load();
    mounts_recover();
    settings_watch();
    vaults_watch();
    if (argc > 2) {
        app = g_application_new(id, G_APPLICATION_NON_UNIQUE);
        g_application_register(app, NULL, NULL);
        tray_init();
    }
    nofront_end = quit;
    nofront_later = true;
    g_io_add_watch(in, G_IO_IN | G_IO_HUP, told, NULL);
    over();
    g_main_loop_run(loop);
    vaults_lock_all_now();
    over();
    return 0;
}
