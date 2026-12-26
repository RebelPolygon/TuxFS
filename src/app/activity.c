/* TuxFS - running file operations: progress, questions, results.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "app.h"
#include "front.h"

typedef struct {
    char     *name, *details;
    bool      folders, can_replace;
    OpAnswer  answer;
    bool      for_all, done;
} Conflict;

#define SAMPLES 64                  /* ten in a second */

typedef struct {
    ActivityView view;              /* has to be the first */
    Op        *op;
    OpKind     kind;
    TfVault   *from, *to;           /* references, may be NULL */
    char      *what;
    guint      timer;
    gpointer   asked;               /* the question that is shown, or NULL */
    GMutex     lock;
    GCond      answered;
    Conflict  *conflict;            /* the thread is waiting for this one */
    bool       cancelled;
    bool       optional;            /* gives way if the vault is needed */
    ActivityDone done;              /* of OP_OTHER */
    gpointer   data;
    gint64     began;
    struct {
        gint64  when;
        guint64 bytes;
    }          samples[SAMPLES];    /* of the last seconds, as a ring */
    guint      n_samples;
    gint64     since;               /* the time and the bytes that its speed counts from */
    guint64    before;
} Activity;

static GList *running;

static void tell_progress(void);

void something_to_lose(void)
{
    bool text = false, work = activity_running(NULL);
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = g_list_model_get_item(vaults(), i);
        text = text || (tv->vault && front_unsaved(tv));
    }
    front_hold_session(work ? "Files are being processed"
                       : text ? "A text is not saved" : NULL, work);
}

static void activity_free(Activity *a)
{
    running = g_list_remove(running, a);
    something_to_lose();
    if (a->timer)
        g_source_remove(a->timer);
    front_activity_end(&a->view);
    if (a->kind == OP_OTHER && a->from)
        vault_release(a->from);
    op_free(a->op);
    g_clear_object(&a->from);
    g_clear_object(&a->to);
    g_free(a->view.detail);
    g_free(a->view.rest);
    g_free(a->view.file);
    g_free(a->what);
    g_mutex_clear(&a->lock);
    g_cond_clear(&a->answered);
    g_free(a);
    tell_progress();
}

/* ---- questions ------------------------------------------------------------------ */

static void conflict_answered(int response, unsigned checked, gpointer data)
{
    Activity *a = data;
    g_mutex_lock(&a->lock);
    Conflict *c = a->conflict;
    if (c && !c->done) {
        static const OpAnswer answers[] = {OP_ANSWER_CANCEL, OP_ANSWER_SKIP,
                                           OP_ANSWER_KEEP_BOTH, OP_ANSWER_REPLACE};
        c->answer = response < 0 ? OP_ANSWER_CANCEL : answers[response];
        c->for_all = checked & 1;
        c->done = true;
        g_cond_signal(&a->answered);
    }
    a->asked = NULL;
    g_mutex_unlock(&a->lock);
}

static gboolean conflict_show(gpointer data)
{
    Activity *a = data;
    g_mutex_lock(&a->lock);
    const Conflict *c = a->conflict;
    if (c && !c->done) {
        g_autofree char *name = display_name(c->name);
        g_autofree char *title = g_strdup_printf(
            c->folders ? "A folder “%s” already exists" : "“%s” already exists", name);
        Question q = {
            .title = title,
            .body = c->folders ? "Merging adds the new files to the folder that is "
                                 "there. You are asked again if files collide."
                    : c->can_replace ? c->details
                                     : "One is a folder and the other a file.",
            .labels = {"Cancel", "Skip", "Keep both",
                       !c->can_replace ? NULL : c->folders ? "Merge" : "Replace"},
            .destructive = !c->folders,
            /* Return should neither overwrite something nor end it all. */
            .standard = c->folders ? 0 : 2,
            .checks = {"Do this for all other conflicts"}};
        a->asked = front_ask(&q, conflict_answered, a);
    }
    g_mutex_unlock(&a->lock);
    return G_SOURCE_REMOVE;
}

/* What helps to tell which one is needed. */
static char *compare(const struct stat *there, const struct stat *coming)
{
    if (there->st_size == coming->st_size && there->st_mtime == coming->st_mtime)
        return g_strdup("Both have the same size and time.");
    g_autofree char *size_there = format_size((guint64)there->st_size);
    g_autofree char *size_coming = format_size((guint64)coming->st_size);
    g_autofree char *time_there = format_time(there->st_mtime);
    g_autofree char *time_coming = format_time(coming->st_mtime);
    return g_strdup_printf("There already: %s, %s\nThe new one: %s, %s", size_there,
                           time_there, size_coming, time_coming);
}

/* In the operation's thread. */
static OpAnswer ask(Op *op, const OpConflict *conflict, bool *for_all, gpointer data)
{
    Activity *a = data;
    Conflict c = {g_strdup(conflict->name), compare(conflict->there, conflict->coming),
                  conflict->folders, conflict->can_replace, OP_ANSWER_CANCEL, false, false};
    g_mutex_lock(&a->lock);
    if (!a->cancelled) {
        a->conflict = &c;
        g_idle_add(conflict_show, a);
        while (!c.done)
            g_cond_wait(&a->answered, &a->lock);
        a->conflict = NULL;
    }
    g_mutex_unlock(&a->lock);
    g_free(c.name);
    g_free(c.details);
    *for_all = c.for_all;
    return c.answer;
}

/* ---- results ---------------------------------------------------------------------- */

static void start_wiping(GPtrArray *originals);

static void wipe_answered(int response, unsigned checked, gpointer data)
{
    if (response == 1)
        start_wiping(data);
    else
        g_ptr_array_unref(data);
}

static void show_errors(const Activity *a, const char *title)
{
    GPtrArray *errors = op_errors(a->op);
    g_autoptr(GString) s = g_string_new(NULL);
    for (guint i = 0; i < errors->len; i++) {
        g_autofree char *line = display_name(errors->pdata[i]);
        g_string_append_printf(s, "%s%s", i ? "\n" : "", line);
    }
    Question q = {.title = title, .labels = {"OK"}, .lines = s->str};
    front_ask(&q, NULL, NULL);
}

static const char *verb(const Activity *a)
{
    switch (a->kind) {
    case OP_COPY:   return !a->from ? "Imported" : !a->to ? "Exported" : "Copied";
    case OP_MOVE:   return "Moved";
    case OP_DELETE: return "Deleted";
    case OP_WIPE:   return "Wiped";
    default:        return "Checked";
    }
}

/* After a while, the user may be doing something else. */
static G_GNUC_PRINTF(2, 3) void report(const Activity *a, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    g_autofree char *text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    toast("%s", text);
    if (g_get_monotonic_time() - a->began < 10 * G_USEC_PER_SEC || front_has_focus() ||
        background_is_on())
        return;
    g_autoptr(GNotification) n = note_new(text);
    g_application_send_notification(g_application_get_default(), "done", n);
}

static gboolean finished_idle(gpointer data)
{
    Activity *a = data;
    guint errors = op_errors(a->op)->len, done = op_items_done(a->op);
    bool cancelled = op_cancelled(a->op), skipped = false;
    GPtrArray *originals = NULL;
    char n[32];

    if (a->kind == OP_OTHER) {
        ActivityDone func = a->done;
        gpointer func_data = a->data;
        if (a->from)
            tf_vault_changed(a->from);
        activity_free(a);
        func(cancelled, func_data);
        return G_SOURCE_REMOVE;
    }
    if (a->kind == OP_WIPE) {
        g_auto(GStrv) wiped = op_wiped(a->op);
        traces_forget(wiped);
    }
    if (errors && a->kind == OP_CHECK) {
        g_autofree char *title = g_strdup_printf(
            errors == 1 ? "Found a problem" : "Found %u problems", errors);
        show_errors(a, title);
    } else if (errors) {
        g_autofree char *title =
            g_strdup_printf("%s %s, but not everything", verb(a), format_items(done, n));
        show_errors(a, title);
    } else if (cancelled) {
        toast(done ? "Cancelled after %s" : "Cancelled", format_items(done, n));
    } else if (a->kind == OP_CHECK) {
        g_autofree char *body = g_strdup_printf(
            "All %u items could be read, and nothing was tampered with.", done);
        tell("The vault is in good order", body);
    } else if (a->kind == OP_COPY && !a->from && settings.ask_to_wipe && done &&
               (originals = op_take_originals(a->op))) {
        OpProgress p;
        op_progress(a->op, &p);
        skipped = p.items_done < p.items_total;
        g_free(p.current);
    } else if (done) {
        report(a, "%s %s", verb(a), format_items(done, n));
    }
    if (a->from)
        tf_vault_changed(a->from);
    if (a->to)
        tf_vault_changed(a->to);
    activity_free(a);

    if (originals) {
        g_autofree char *title = g_strdup_printf("Imported %s", format_items(done, n));
        g_autofree char *body = g_strconcat(
            "The unencrypted originals are still where they were. TuxFS can overwrite "
            "and delete them.", skipped ? " What was skipped stays untouched." : "",
            "\n\nOn SSDs and on some filesystems, such as btrfs, overwriting does not "
            "reliably remove old data.", NULL);
        Question q = {.title = title, .body = body, .labels = {"Keep them", "Wipe originals"},
                      .destructive = true};
        front_ask(&q, wipe_answered, originals);
    }
    return G_SOURCE_REMOVE;
}

static void finished(Op *op, gpointer data)
{
    g_idle_add(finished_idle, data);
}

/* ---- progress ----------------------------------------------------------------------- */

/* Whether it stands still until the user has answered. */
static bool has_question(Activity *a)
{
    g_mutex_lock(&a->lock);
    const bool has = a->conflict;
    g_mutex_unlock(&a->lock);
    return has;
}

/* Bytes in a second, lately and on the whole. 0 while it is too early to tell. */
static double speed(const Activity *a, bool lately)
{
    const guint n = MIN(a->n_samples, SAMPLES), last = (a->n_samples - 1) % SAMPLES;
    const guint first = lately ? a->n_samples > SAMPLES ? a->n_samples % SAMPLES : 0 : last;
    if (!n)
        return 0;
    const gint64 since = lately ? a->samples[first].when : a->since;
    const guint64 before = lately ? a->samples[first].bytes : a->before;
    const double t = (double)(a->samples[last].when - since) / G_USEC_PER_SEC;
    return t < 1 ? 0 : (double)(a->samples[last].bytes - before) / t;
}

static char *time_left(double seconds)
{
    const int s = (int)MIN(seconds, 1e7), m = (s + 30) / 60;
    return s < 5          ? g_strdup("a few seconds left")
           : s < 55       ? g_strdup_printf("%d seconds left", (s + 4) / 5 * 5)
           : m < 2        ? g_strdup("about a minute left")
           : m < 60       ? g_strdup_printf("%d minutes left", m)
           : m % 60 && m < 600
               ? g_strdup_printf("%d h %d min left", m / 60, m % 60)
               : g_strdup_printf("%d hours left", (m + 30) / 60);
}

/* How fast it is, and how long it will take. */
static char *outlook(Activity *a, const OpProgress *p)
{
    const gint64 clock = g_get_monotonic_time();
    if (has_question(a) || !a->since) {     /* counts from here on */
        a->n_samples = 0;
        a->since = clock;
        a->before = p->bytes_done;
        if (has_question(a))
            return g_strdup("Waiting for your answer");
    }
    const guint at = a->n_samples++ % SAMPLES;
    a->samples[at].when = clock;
    a->samples[at].bytes = p->bytes_done;
    const double now = speed(a, true), mean = speed(a, false);
    if (p->bytes_done >= p->bytes_total)
        return g_strdup(p->bytes_total ? "Finishing…" : "");
    if (mean < 1)
        return g_strdup("");
    if (now < 1)
        return g_strdup("Waiting for the drive…");
    g_autofree char *fast = format_size((guint64)now);
    g_autofree char *left =
        time_left((double)(p->bytes_total - p->bytes_done) / ((now + mean) / 2));
    return g_strdup_printf("%s/s · %s", fast, left);
}

static gboolean update(gpointer data)
{
    Activity *a = data;
    OpProgress p;
    op_progress(a->op, &p);
    g_free(a->view.detail);
    g_free(a->view.rest);
    g_free(a->view.file);
    if (p.counting) {
        a->view.part = -1;
        a->view.detail = g_strdup_printf("Counting: %u items", p.items_total);
        a->view.rest = g_strdup("");
    } else if (p.bytes_total) {
        g_autofree char *done = format_size(p.bytes_done);
        g_autofree char *total = format_size(p.bytes_total);
        a->view.part = MIN(1, (double)p.bytes_done / (double)p.bytes_total);
        a->view.detail = g_strdup_printf("%s of %s", done, total);
        a->view.rest = outlook(a, &p);
    } else {
        a->view.part = p.items_total ? MIN(1, (double)p.items_done / p.items_total) : 0;
        a->view.detail = g_strdup_printf("%u of %u", p.items_done, p.items_total);
        a->view.rest = g_strdup("");
    }
    a->view.file = p.current && p.items_total > 1
                       ? display_name(vault_path_name(p.current)) : NULL;
    g_free(p.current);
    front_activity_update(&a->view);
    tell_progress();
    return G_SOURCE_CONTINUE;
}

/* ---- all of them together ---------------------------------------------------------------- */

/* What docks and task bars listen to: a line below the icon of the program. */
static void tell_dock(int percent)
{
    GApplication *app = g_application_get_default();
    GDBusConnection *bus = app ? g_application_get_dbus_connection(app) : NULL;
    g_autofree char *uri = g_strdup_printf("application://%s.desktop", app_icon());
    GVariantBuilder b;
    if (!bus)
        return;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "progress", g_variant_new_double(MAX(percent, 0) / 100.0));
    g_variant_builder_add(&b, "{sv}", "progress-visible", g_variant_new_boolean(percent >= 0));
    g_dbus_connection_emit_signal(bus, NULL, "/org/tuxfs/progress",
                                  "com.canonical.Unity.LauncherEntry", "Update",
                                  g_variant_new("(sa{sv})", uri, &b), NULL);
}

static void tell_progress(void)
{
    static int told = -1;
    const gint64 now = g_get_monotonic_time();
    double sum = 0;
    int n = 0;
    for (GList *l = running; l; l = l->next) {
        const Activity *a = l->data;
        /* Most are over before anybody could read it. */
        if (a->view.part < 0 || now - a->began < G_USEC_PER_SEC)
            continue;
        sum += a->view.part;
        n++;
    }
    const int percent = n ? (int)(100 * sum / n) : -1;
    if (percent == told)
        return;
    told = percent;
    front_progress(percent);
    tray_progress(percent);
    tell_dock(percent);
}

void activity_stop(ActivityView *a)
{
    op_cancel(((Activity *)a)->op);
}

static Activity *activity_new(OpKind kind, TfVault *from, const char *what)
{
    Activity *a = g_new0(Activity, 1);
    a->kind = kind;
    a->from = from ? g_object_ref(from) : NULL;
    a->view.what = a->what = g_strdup(what);
    a->view.part = -1;
    a->view.detail = g_strdup("");
    a->view.rest = g_strdup("");
    a->began = g_get_monotonic_time();
    g_mutex_init(&a->lock);
    g_cond_init(&a->answered);
    running = g_list_append(running, a);
    front_activity_begin(&a->view);
    something_to_lose();
    a->timer = g_timeout_add(100, update, a);
    return a;
}

void activity_start(OpKind kind, TfVault *from, char *const *paths, TfVault *to,
                    const char *dest, const char *what)
{
    /* It may have been locked while a dialog was open. */
    if ((from && !from->vault) || (to && !to->vault)) {
        toast("“%s” is locked", from && !from->vault ? from->name : to->name);
        return;
    }
    Activity *a = activity_new(kind, from, what);
    OpCallbacks cb = {ask, finished, a};
    g_auto(GStrv) avoid = vaults_places(!from);
    a->to = to ? g_object_ref(to) : NULL;
    a->op = op_start(kind, from ? from->vault : NULL, paths,
                     to ? to->vault : NULL, dest, avoid, &cb);
}

static void start_wiping(GPtrArray *originals)
{
    Activity *a = activity_new(OP_WIPE, NULL, "Wiping the originals");
    OpCallbacks cb = {ask, finished, a};
    a->op = op_start_wipe(originals, &cb);
}

bool activity_run(TfVault *tv, const char *what, bool optional, const char *target,
                  ActivityWork work, ActivityDone done, gpointer data)
{
    g_autoptr(GError) e = NULL;
    if (tv && !vault_claim(tv, &e)) {
        if (!optional)
            tell(tv->name, e->message);
        return false;
    }
    Activity *a = activity_new(OP_OTHER, tv, what);
    OpCallbacks cb = {NULL, finished, a};
    a->optional = optional;
    a->done = done;
    a->data = data;
    a->op = op_run(work, data, target, &cb);
    return true;
}

static bool concerns(const Activity *a, TfVault *tv)
{
    return !tv || a->from == tv || a->to == tv;
}

bool activity_running(TfVault *tv)
{
    for (GList *l = running; l; l = l->next)
        if (concerns(l->data, tv))
            return true;
    return false;
}

bool activity_waits(TfVault *tv)
{
    bool waits = false;
    for (GList *l = running; l; l = l->next) {
        Activity *a = l->data;
        if (!concerns(a, tv))
            continue;
        waits = waits || has_question(a);
    }
    return waits;
}

static void cancel(TfVault *tv, bool optional_only)
{
    for (GList *l = running, *next; l; l = next) {
        Activity *a = l->data;
        next = l->next;
        if (!concerns(a, tv) || (optional_only && !a->optional))
            continue;
        op_cancel(a->op);
        g_mutex_lock(&a->lock);
        a->cancelled = true;
        if (a->conflict) {
            a->conflict->done = true;       /* its answer says "cancel" */
            g_cond_signal(&a->answered);
        }
        gpointer asked = a->asked;
        g_mutex_unlock(&a->lock);
        if (asked)
            front_withdraw(asked);
        /* Joins the thread; whatever it still scheduled must not run. */
        Op *op = a->op;
        a->op = NULL;
        op_free(op);
        while (g_idle_remove_by_data(a))
            ;
        ActivityDone done = a->done;
        gpointer data = a->data;
        activity_free(a);
        if (done)
            done(true, data);
    }
}

void activity_cancel(TfVault *tv)
{
    cancel(tv, false);
}

bool activity_yield(TfVault *tv)
{
    cancel(tv, true);
    return !activity_running(tv);
}
