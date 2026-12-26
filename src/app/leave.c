/* TuxFS - locking on request, and quitting: asks before something gets lost.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * What may be asked: a text is not saved, files are still being copied, programs use the
 * mounted folder, or changes cannot be written. There is never more than one question at
 * a time. When locking, vaults without a question do not wait for the others. Before
 * quitting, everything is asked first, so that "Cancel" leaves all as it was. */
#include <glib/gstdio.h>

#include "app.h"
#include "front.h"

typedef enum { ASK_NOTHING, ASK_TEXT, ASK_WORK, ASK_USERS, ASK_UNWRITTEN } Ask;

typedef struct {
    TfVault  *tv;
    LockFlags flags;
    bool      discard, stop;        /* the answers for a text, a running operation */
    bool      saving, locking;
    bool      looked;               /* for programs that use it */
    gpointer  question;             /* about these, while it is open */
    bool      solved;               /* there are none any more, so it goes by itself */
    bool      ready;                /* locked, or the user wants to keep it open */
    Ask       ask;
    char     *why;                  /* for ASK_UNWRITTEN */
    void    (*after)(TfVault *tv);  /* once it is locked, or NULL */
} Leaver;

typedef struct {
    GPtrArray *all;                 /* Leaver* */
    LeaveThen  then;
    bool       asking, stays;       /* a dialog is open; something is kept open */
    bool       stop, stopped;       /* when quitting: end all operations */
    bool       just_locked;         /* one more */
    bool       warned;              /* when quitting: the user knows that vaults are open */
    guint      timer, users_timer;
} Leave;

static Leave *current;              /* only one at a time */
static bool out_of_sight;           /* the window, while the vaults are being locked */
static bool came_back;              /* it does not go twice */
static guint sight_timer;

static void leaver_free(gpointer data)
{
    Leaver *l = data;
    g_object_unref(l->tv);
    g_free(l->why);
    g_free(l);
}

static void go_on(void);
static void finish(bool stays);

static gboolean go_on_later(gpointer data)
{
    current->timer = 0;
    go_on();
    return G_SOURCE_REMOVE;
}

static void wait_a_moment(void)
{
    if (!current->timer)
        current->timer = g_timeout_add(50, go_on_later, NULL);
}

static bool quitting(void)
{
    return current->then == LEAVE_QUIT;
}

static Leaver *leaver_of(TfVault *tv)
{
    for (guint i = 0; current && i < current->all->len; i++) {
        Leaver *l = current->all->pdata[i];
        if (l->tv == tv)
            return l;
    }
    return NULL;
}

/* ---- the window ------------------------------------------------------------------------ */

#define PATIENCE 1500               /* milliseconds */
#define LARGE    (100 << 20)        /* bytes */

static void back_in_sight(void)
{
    g_clear_handle_id(&sight_timer, g_source_remove);
    if (out_of_sight || background_is_on())
        app_show();
    out_of_sight = false;
}

static gboolean takes_longer(gpointer data)
{
    sight_timer = 0;
    came_back = true;
    back_in_sight();
    return G_SOURCE_REMOVE;
}

/* The file of such a vault has to be written anew, which shows how far it is. */
static bool much_to_write(TfVault *tv)
{
    GStatBuf st;
    return tv->packed && vault_generation(tv->vault) && !g_stat(tv->path, &st) &&
           st.st_size > LARGE;
}

/* When nothing is left to ask, the window goes first and the vaults are locked then: nobody
 * wants to see how their pages turn into forms for unlocking. But if that takes its time,
 * the window comes back, as the computer or a drive had better stay on until it is done. */
static void vanish(void)
{
    const bool in_sight = !out_of_sight && !background_is_on();
    if (came_back)
        return;
    for (guint i = 0; in_sight && i < current->all->len; i++) {
        const Leaver *l = current->all->pdata[i];
        if (l->tv->vault && much_to_write(l->tv))
            return;
    }
    if (in_sight) {
        front_hide();
        out_of_sight = true;
    }
    if (!sight_timer)
        sight_timer = g_timeout_add(PATIENCE, takes_longer, NULL);
}

/* ---- questions -------------------------------------------------------------------- */

static void saved(bool ok, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    Leaver *l = leaver_of(tv);
    if (!l)
        return;
    l->saving = false;
    if (!ok) {                      /* the text's own page has told why */
        l->ready = true;
        current->stays = true;
    }
    go_on();
}

/* The user would rather stay. */
static void stay(Leaver *l)
{
    current->stays = true;
    if (current->then == LEAVE_STAY) {
        l->ready = true;
        return;
    }
    /* Then there is no use in asking about the other vaults. */
    for (guint i = 0; i < current->all->len; i++)
        ((Leaver *)current->all->pdata[i])->ready = true;
}

static void answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    Leaver *l = leaver_of(tv);
    if (!l)
        return;
    Ask ask = l->ask;
    const bool solved = l->solved;
    l->ask = ASK_NOTHING;
    l->question = NULL;
    l->solved = current->asking = false;
    g_clear_handle_id(&current->users_timer, g_source_remove);
    if (solved) {
        /* It goes on as if there had been nothing to ask. */
    } else if (response < 1) {
        stay(l);
    } else if (ask == ASK_TEXT && response == 2) {
        l->saving = true;
        front_save(tv, saved, g_object_ref(tv));
    } else if (ask == ASK_TEXT) {
        l->discard = true;
    } else if (ask == ASK_WORK) {
        l->stop = true;
    } else if (ask == ASK_USERS) {
        l->flags |= LOCK_FORCE;
    } else {
        l->flags |= LOCK_FORCE | LOCK_DISCARD;
    }
    go_on();
}

static void quit_answered(int response, unsigned checked, gpointer data)
{
    current->asking = false;
    current->warned = true;
    if (response == 1)
        go_on();
    else
        finish(true);
}

/* The user may close the files there, instead of answering here. And when the session ends,
 * the other programs end as well. */
static gboolean still_used(gpointer data)
{
    for (guint i = 0; i < current->all->len; i++) {
        Leaver *l = current->all->pdata[i];
        if (!l->question || vault_in_use(l->tv))
            continue;
        l->solved = true;
        current->users_timer = 0;
        front_withdraw(l->question);        /* leads to answered() */
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

/* Nothing would be lost, but the user may not know that they are open. */
static bool ask_to_quit(void)
{
    g_autoptr(GString) open = g_string_new(NULL), mounted = g_string_new(NULL);
    int n = 0, n_mounted = 0;
    for (guint i = 0; i < current->all->len; i++) {
        TfVault *tv = ((Leaver *)current->all->pdata[i])->tv;
        if (!tv->vault)
            continue;
        g_string_append_printf(open, "%s“%s”", n++ ? ", " : "", tv->name);
        if (tv->mount)
            g_string_append_printf(mounted, "%s“%s”", n_mounted++ ? ", " : "", tv->name);
    }
    if (!n)
        return false;
    g_autofree char *title = n == 1 ? g_strdup_printf("Quit and lock %s?", open->str)
                                    : g_strdup_printf("Quit and lock %d vaults?", n);
    if (n == 1 && n_mounted)
        g_string_append(open, " is still unlocked and mounted as a folder. Quitting unmounts "
                              "and locks it.");
    else
        g_string_append_printf(open, " %s still unlocked.", n == 1 ? "is" : "are");
    if (n > 1 && n_mounted)
        g_string_append_printf(open, " Quitting also unmounts %s.", mounted->str);
    Question q = {.title = title, .body = open->str, .labels = {"Cancel", "Lock and quit"}};
    back_in_sight();
    current->asking = true;
    front_ask(&q, quit_answered, NULL);
    return true;
}

static void ask_now(Leaver *l)
{
    bool quit = quitting();
    const char *then = quit ? "quit" : "lock";
    g_autofree char *title = NULL, *body = NULL, *button = NULL, *save = NULL;
    Question q = {.labels = {"Cancel"}, .destructive = true};
    back_in_sight();
    current->asking = current->warned = true;
    if (l->ask == ASK_TEXT) {
        g_autofree char *name = front_unsaved_name(l->tv);
        title = g_strdup_printf("Save the changes to %s?", name);
        body = g_strdup_printf("That is in “%s”. Without saving, what you changed is lost.",
                               l->tv->name);
        q.labels[1] = button = g_strdup_printf("Discard and %s", then);
        q.labels[2] = save = g_strdup_printf("Save and %s", then);
        q.destructive = false;
    } else if (l->ask == ASK_WORK) {
        title = g_strdup("Files are still being processed");
        body = g_strdup_printf("Locking “%s” now stops that. Files that are not finished "
                               "will be missing.", l->tv->name);
        q.labels[1] = "Stop and lock";
    } else if (l->ask == ASK_USERS) {
        g_autofree char *names = vault_users(l->tv);
        title = g_strdup_printf("“%s” is in use by other programs", l->tv->name);
        /* Names what keeps the folder busy, as "device is busy" helps nobody. */
        body = g_strdup_printf("%s %s files of it open. Close them there first. Going on "
                               "anyway takes them away from there, and unsaved work may be "
                               "lost.", *names ? names : "Another program may",
                               *names ? has_or_have(names) : "still have");
        q.labels[1] = button = g_strdup_printf("%s anyway", quit ? "Quit" : "Lock");
    } else {
        title = g_strdup_printf("The last changes to “%s” could not be written", l->tv->name);
        body = g_strdup_printf("%s. The vault is still open, so nothing is lost yet. Make "
                               "sure that its place has space and is connected, then try "
                               "again.", l->why);
        q.labels[1] = button = g_strdup_printf("%s and lose them", quit ? "Quit" : "Lock");
    }
    q.title = title;
    q.body = body;
    /* If it is not known who uses it, nobody can tell when that ends. */
    const bool look = l->ask == ASK_USERS && vault_in_use(l->tv);
    gpointer question = front_ask(&q, answered, g_object_ref(l->tv));
    if (look && question) {
        l->question = question;
        current->users_timer = g_timeout_add(700, still_used, NULL);
    }
}

/* ---- locking ---------------------------------------------------------------------- */

static void locked(TfVault *tv, GError *error, gpointer data)
{
    Leaver *l = leaver_of(tv);
    if (!l) {
        if (error)
            vault_tell_error(tv, error);
        return;
    }
    l->locking = false;
    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_BUSY) && vault_is_out(tv)) {
        l->ask = ASK_USERS;
    } else if (g_error_matches(error, VAULT_ERROR, VAULT_ERROR_UNWRITTEN)) {
        g_free(l->why);
        l->why = g_strdup(error->message);
        l->ask = ASK_UNWRITTEN;
    } else {
        l->ready = true;
        current->just_locked = true;
        if (error) {                /* it is locked, but not all is well */
            current->stays = true;
            back_in_sight();
            vault_tell_error(tv, error);
        }
    }
    go_on();
}

/* Finds out what has to be asked first, and whether anything has. */
static bool questions(Leaver *l)
{
    if (l->ready || l->ask || l->saving || l->locking)
        return !l->ready && !l->locking;
    if (!l->discard && l->tv->vault && front_unsaved(l->tv))
        l->ask = ASK_TEXT;
    else if (!l->stop && !current->stop && l->tv->vault && activity_running(l->tv))
        l->ask = ASK_WORK;
    else if (quitting() && !l->looked && l->tv->vault && vault_is_out(l->tv)) {
        /* Now, as the window would have to come back for it otherwise. And an editor does not
         * keep the file open, but wants to save it later. */
        l->looked = true;
        if (vault_in_use(l->tv))
            l->ask = ASK_USERS;
    }
    return l->ask != ASK_NOTHING;
}

static void lock(Leaver *l)
{
    if (l->ready || l->ask || l->saving || l->locking)
        return;
    vault_stop_waiting(l->tv);
    if (l->tv->busy) {
        wait_a_moment();
    } else if (!l->tv->vault) {
        l->ready = true;
    } else {
        l->locking = true;
        tf_vault_lock(l->tv, l->flags, locked, NULL);
    }
}

static void finish(bool stays)
{
    Leave *l = g_steal_pointer(&current);
    LeaveThen then = l->stays || stays ? LEAVE_STAY : l->then;
    if (l->timer)
        g_source_remove(l->timer);
    if (l->users_timer)
        g_source_remove(l->users_timer);
    for (guint i = 0; then == LEAVE_STAY && i < l->all->len; i++) {
        const Leaver *one = l->all->pdata[i];
        if (one->after && !one->tv->vault)
            one->after(one->tv);
    }
    g_ptr_array_unref(l->all);
    g_free(l);
    if (then == LEAVE_STAY && out_of_sight)
        back_in_sight();
    g_clear_handle_id(&sight_timer, g_source_remove);
    if (then == LEAVE_STAY)
        came_back = false;
    if (then == LEAVE_HIDE && background_begin(false))
        out_of_sight = came_back = false;       /* it knows how to bring the window back */
    else if (then == LEAVE_HIDE)
        leave_all(LEAVE_QUIT);      /* the last mounted vault is gone by now */
    else if (then == LEAVE_QUIT)
        front_end();
}

static void go_on(void)
{
    bool open_questions = false, all_ready = true;
    if (current->asking)
        return;
    if (quitting() && !current->stop && activity_running(NULL)) {
        current->asking = current->stop = true;     /* it is only seen after a yes */
        back_in_sight();
        Question q = {
            .title = "Files are still being processed",
            .body = "Quitting stops that. Files that are not finished will be missing.",
            .labels = {"Cancel", "Stop and quit"},
            .destructive = true};
        front_ask(&q, quit_answered, NULL);
        return;
    }
    for (guint i = 0; i < current->all->len; i++) {
        Leaver *l = current->all->pdata[i];
        open_questions = questions(l) || open_questions;
        if (l->ask && !current->asking)
            ask_now(l);
    }
    if (quitting() && !open_questions && !current->warned && ask_to_quit())
        return;
    if (quitting() && !open_questions && !current->stopped) {
        activity_cancel(NULL);
        current->stop = current->stopped = true;    /* what comes now is wanted */
    }
    if (current->then != LEAVE_STAY && !open_questions)
        vanish();
    for (guint i = 0; i < current->all->len; i++) {
        Leaver *l = current->all->pdata[i];
        if (current->then == LEAVE_STAY || !open_questions)
            lock(l);
        all_ready = all_ready && l->ready;
    }
    if (!all_ready || current->asking)
        return;
    /* The repair data of what was locked is brought up to date now, which begins after
     * locked() was told about it. */
    if (quitting() && !current->stays && (current->just_locked || activity_running(NULL))) {
        current->just_locked = false;
        wait_a_moment();
    } else {
        finish(false);
    }
}

static void leave_these(TfVault *const *tvs, guint n, LeaveThen then, bool agreed)
{
    bool running = current != NULL;
    if (!running) {
        current = g_new0(Leave, 1);
        current->all = g_ptr_array_new_with_free_func(leaver_free);
    }
    current->then = MAX(current->then, then);
    current->warned = current->warned || agreed;
    for (guint i = 0; i < n; i++) {
        Leaver *l = leaver_of(tvs[i]);
        if (l && !(l->ready && tvs[i]->vault))
            continue;               /* on its way */
        if (l)
            g_ptr_array_remove(current->all, l);
        l = g_new0(Leaver, 1);
        l->tv = g_object_ref(tvs[i]);
        g_ptr_array_add(current->all, l);
    }
    go_on();
}

void leave(TfVault *const *tvs, guint n, LeaveThen then)
{
    leave_these(tvs, n, then, false);
}

void leave_then(TfVault *tv, void (*after)(TfVault *tv))
{
    leave(&tv, 1, LEAVE_STAY);
    Leaver *l = leaver_of(tv);
    if (l)
        l->after = after;
    else if (!tv->vault)
        after(tv);
}

static void leave_some(bool only_open, bool not_mounted, LeaveThen then, bool agreed)
{
    g_autoptr(GPtrArray) a = g_ptr_array_new_with_free_func(g_object_unref);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        if (only_open && !tv->vault)
            continue;
        if (not_mounted && (vault_is_out(tv) || tv->busy || activity_running(tv)))
            continue;
        g_ptr_array_add(a, g_object_ref(tv));
    }
    leave_these((TfVault *const *)a->pdata, a->len, then, agreed);
}

void leave_all(LeaveThen then)
{
    leave_some(then != LEAVE_QUIT, false, then, false);
}

void leave_at_once(void)
{
    leave_some(false, false, LEAVE_QUIT, true);
}

/* While a vault is open, TuxFS goes on in the tray. Else there is nothing to go on for. */
void leave_window(void)
{
    bool open = false;
    for (guint i = 0; !open && i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        open = tv->vault || tv->busy;
    }
    if (open && settings.stay_in_tray && background_to_tray())
        return;
    if (settings.stay_for_mounted && vaults_mounted(NULL))
        leave_some(true, true, LEAVE_HIDE, false);
    else
        leave_all(LEAVE_QUIT);
}
