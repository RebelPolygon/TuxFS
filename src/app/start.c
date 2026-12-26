/* TuxFS - start and end of the program.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each front end runs once: starting it again shows the window that is there. Two different
 * ones can run at the same time. They have the same settings and the same list of vaults,
 * see settings.c and vaults.c, and take turns with each vault, see claim.c. */
#include <glib-unix.h>
#include <signal.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/resource.h>

#include "app.h"
#include "front.h"

static bool in_background;          /* tuxfs --background, until that is settled */
static bool user_needed;            /* a vault could not be opened just like that */
static bool create_wanted;          /* tuxfs --create */

void app_show(void)
{
    front_show();
    background_end();
}

/* ---- actions, also for notifications and other programs -------------------------------- */

static void act_create(GSimpleAction *a, GVariant *p, gpointer app)
{
    front_form(FORM_CREATE, NULL);
}

static void act_show(GSimpleAction *a, GVariant *p, gpointer app)
{
    app_show();
}

static void act_lock_all(GSimpleAction *a, GVariant *p, gpointer app)
{
    leave_all(LEAVE_STAY);
}

/* Another TuxFS wants to have a vault that is open here. */
static void act_hand_over(GSimpleAction *a, GVariant *path, gpointer app)
{
    vault_hand_over(path);
}

static void act_quit(GSimpleAction *a, GVariant *p, gpointer app)
{
    leave_all(LEAVE_QUIT);
}

static void act_lock_and_quit(GSimpleAction *a, GVariant *p, gpointer app)
{
    leave_at_once();
}

/* ---- the vaults that open at the start ------------------------------------------------ */

static void start_unlocked(TfVault *tv, GError *error, gpointer data)
{
    if (!error || g_error_matches(error, VAULT_ERROR, VAULT_ERROR_IN_USE))
        return;                     /* the other TuxFS has it open already */
    user_needed = true;
    toast("“%s” could not be unlocked: %s", tv->name, error->message);
}

/* Waits for them, and for the panel, which may be starting as well. With an icon there or a
 * mounted vault, and none that needs a password, there is no need for the window. */
static gboolean start_settled(gpointer app)
{
    static int waited;
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (tv->busy && !user_needed)
            return G_SOURCE_CONTINUE;
    }
    if (in_background && !user_needed && settings.tray && !tray_is_there() && ++waited < 100)
        return G_SOURCE_CONTINUE;
    if (in_background && (user_needed || !(background_to_tray() || background_begin(true))))
        front_show();
    in_background = false;
    g_application_release(app);
    return G_SOURCE_REMOVE;
}

static void unlock_at_start(void)
{
    TfVault *first = NULL;
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (!first || (tv->open_at_start && !first->open_at_start))
            first = tv;
        /* Without a saved key, the user has to enter the password. */
        if (tv->open_at_start && tv->has_saved_key && settings.allow_saved_keys)
            tf_vault_unlock(tv, NULL, false, 0, start_unlocked, NULL);
        else if (tv->open_at_start)
            user_needed = true;
    }
    if (first)
        front_select(first);
}

/* ---- the program ------------------------------------------------------------------------ */

static void startup(GApplication *app, gpointer data)
{
    static const GActionEntry actions[] = {
        {"create", act_create, NULL, NULL, NULL, {0}},
        {"show", act_show, NULL, NULL, NULL, {0}},
        {"lock-all", act_lock_all, NULL, NULL, NULL, {0}},
        {"hand-over", act_hand_over, "ay", NULL, NULL, {0}},
        {"quit", act_quit, NULL, NULL, NULL, {0}},
        {"lock-and-quit", act_lock_and_quit, NULL, NULL, NULL, {0}}};
    settings_load();
    vaults_load();
    settings_watch();
    vaults_watch();
    guard_init();
    tray_init();
    g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), app);
    front_start(app);
    mounts_recover();
    unlock_at_start();
    vaults_recover();
    autostart_refresh();
    launcher_refresh();
}

static void activate(GApplication *app, gpointer data)
{
    static bool started;
    if (in_background && !started) {
        started = true;
        g_application_hold(app);
        g_timeout_add(100, start_settled, app);
        return;
    }
    started = true;
    in_background = false;          /* the user wants to see it now */
    app_show();
    if (create_wanted)
        front_form(FORM_CREATE, NULL);
    create_wanted = false;
}

static int local_options(GApplication *app, GVariantDict *options, gpointer data)
{
    g_autoptr(GError) e = NULL;
    bool create = g_variant_dict_contains(options, "create");
    bool background = !create && g_variant_dict_contains(options, "background");
    if (!create && !background)
        return -1;                  /* go on as usual */
    in_background = background;     /* read when it registers */
    if (!g_application_register(app, NULL, &e)) {
        g_printerr("tuxfs: %s\n", e->message);
        return 1;
    }
    if (!g_application_get_is_remote(app)) {
        create_wanted = create;
        return -1;
    }
    if (background)
        return 0;                   /* it runs already */
    g_application_activate(app);
    g_action_group_activate_action(G_ACTION_GROUP(app), "create", NULL);
    return 0;
}

/* Folders given on the command line, or dropped on the launcher. */
static void open_folders(GApplication *app, GFile **files, int n, const char *hint,
                         gpointer data)
{
    app_show();
    for (int i = 0; i < n; i++) {
        g_autofree char *path = g_file_get_path(files[i]);
        if (path)
            vaults_add_path(path);
    }
}

static void at_end(GApplication *app, gpointer data)
{
    guard_end();
    settings_save_now();
    vaults_save_now();
}

static gboolean terminated(gpointer unused)
{
    front_end();
    return G_SOURCE_CONTINUE;
}

static const char *own_id;

const char *app_icon(void)
{
    return own_id;
}

void app_prepare(const char *id)
{
    /* Keys and decrypted files must not end up in a core dump. The limit is 1, not 0:
     * the kernel ignores 0 where dumps go to a program (systemd-coredump, apport).
     * PR_SET_DUMPABLE would do it too, but then desktop portals, which show the file
     * dialogs, and PipeWire refuse us as they cannot open /proc/PID/root. */
    struct rlimit core;
    if (!getrlimit(RLIMIT_CORE, &core)) {
        core.rlim_cur = MIN(core.rlim_max, 1);
        setrlimit(RLIMIT_CORE, &core);
    }
    prctl(PR_SET_NAME, "tuxfs");    /* in a bundle, it is the loader's name */
    signal(SIGPIPE, SIG_IGN);
    own_id = id;
    g_set_prgname(id);
    g_set_application_name("TuxFS");
}

bool app_only_version(int argc, char **argv)
{
    bool wanted = argc == 2 && g_str_equal(argv[1], "--version");
    if (wanted)
        puts("TuxFS " TUXFS_VERSION);
    return wanted;
}

GApplication *app_new(GType type)
{
    static const struct {
        const char *name, *text;
    } options[] = {{"create", "Open the form for a new vault"},
                   {"background", "Show the window only if a vault needs a password"},
                   {"version", "Print the version"}};
    GApplication *app = g_object_new(type, "application-id", own_id, "flags",
                                     G_APPLICATION_HANDLES_OPEN, NULL);
    g_application_set_option_context_parameter_string(app, "[VAULT...]");
    g_application_set_option_context_summary(
        app, "Opens gocryptfs and CryFS vaults. Vaults given here are added to the list.");
    for (guint i = 0; i < G_N_ELEMENTS(options); i++)
        g_application_add_main_option(app, options[i].name, 0, 0, G_OPTION_ARG_NONE,
                                      options[i].text, NULL);
    g_signal_connect(app, "handle-local-options", G_CALLBACK(local_options), NULL);
    g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(open_folders), NULL);
    g_signal_connect(app, "shutdown", G_CALLBACK(at_end), NULL);
    g_unix_signal_add(SIGTERM, terminated, NULL);
    g_unix_signal_add(SIGINT, terminated, NULL);
    g_unix_signal_add(SIGHUP, terminated, NULL);
    return app;
}
