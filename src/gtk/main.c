/* TuxFS - the GTK front end.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

static void act_add(GSimpleAction *a, GVariant *p, gpointer app)
{
    add_existing_show();
}

static void act_add_file(GSimpleAction *a, GVariant *p, gpointer app)
{
    add_file_show();
}

static void act_prefs(GSimpleAction *a, GVariant *p, gpointer app)
{
    prefs_show();
}

static void act_keys(GSimpleAction *a, GVariant *p, gpointer app)
{
    keys_show();
}

static void act_lock(GSimpleAction *a, GVariant *p, gpointer app)
{
    main_window_lock();
}

static void act_sidebar(GSimpleAction *a, GVariant *p, gpointer app)
{
    main_window_toggle_list();
}

/* More of these are in app/start.c. */
void front_start(GApplication *app)
{
    static const GActionEntry actions[] = {{"add", act_add, NULL, NULL, NULL, {0}},
                                           {"add-file", act_add_file, NULL, NULL, NULL, {0}},
                                           {"prefs", act_prefs, NULL, NULL, NULL, {0}},
                                           {"keys", act_keys, NULL, NULL, NULL, {0}},
                                           {"lock", act_lock, NULL, NULL, NULL, {0}},
                                           {"sidebar", act_sidebar, NULL, NULL, NULL, {0}}};
    /* All keys are listed in keys.c too. */
    static const char *const accels[][3] = {{"app.create", "<Control>n"},
                                            {"app.add", "<Control>o"},
                                            {"app.prefs", "<Control>comma"},
                                            {"app.keys", "F1", "<Control>question"},
                                            {"app.sidebar", "F9"},
                                            {"app.lock", "<Control>l"},
                                            {"app.lock-all", "<Control><Shift>l"},
                                            {"app.quit", "<Control>q"}};
    theme_init();
    g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), app);
    for (guint i = 0; i < G_N_ELEMENTS(accels); i++) {
        const char *keys[] = {accels[i][1], accels[i][2], NULL};
        gtk_application_set_accels_for_action(GTK_APPLICATION(app), accels[i][0], keys);
    }
    main_window_new(GTK_APPLICATION(app));
}

int main(int argc, char **argv)
{
    app_prepare(TUXFS_APP_ID);
    if (app_only_version(argc, argv))
        return 0;
    g_autoptr(GApplication) app = app_new(GTK_TYPE_APPLICATION);
    /* So that desktops which know about sessions wait at logout until all is written. */
    g_object_set(app, "register-session", TRUE, NULL);
    return g_application_run(app, argc, argv);
}
