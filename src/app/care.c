/* TuxFS - repair data, and vaults that move between a folder and one file.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "front.h"

const int repair_amounts[] = {0, 5, 10, 20, 30, -1};

/* ======================================================================== */
/* Making repair data, or taking it away                                     */
/* ======================================================================== */

typedef struct {
    TfVault *tv;
    char    *path;
    bool     packed, quiet;
    int      percent;
    GError  *error;
} Make;

static void make_work(const Progress *p, gpointer data)
{
    Make *m = data;
    if (m->packed)
        pack_set_repair(m->path, m->percent, p, &m->error);
    else if (m->percent)
        repair_update(m->path, m->percent, p, &m->error);
    else
        repair_remove(m->path, &m->error);
}

static void damage_answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (response == 1)
        repair_check(tv);
}

static void make_free(Make *m)
{
    g_clear_error(&m->error);
    g_object_unref(m->tv);
    g_free(m->path);
    g_free(m);
}

static void make_done(bool cancelled, gpointer data)
{
    Make *m = data;
    if (g_error_matches(m->error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA)) {
        g_autofree char *title = g_strdup_printf("“%s” is damaged", m->tv->name);
        Question q = {.title = title, .body = m->error->message,
                      .labels = {"Not now", "Look for damage"}};
        front_ask(&q, damage_answered, g_object_ref(m->tv));
    } else if (m->error && !g_error_matches(m->error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
        g_autofree char *title =
            g_strdup_printf("The repair data of “%s” was not updated", m->tv->name);
        tell(title, m->error->message);
    } else if (!m->error && !m->quiet) {
        toast(m->percent ? "The repair data of “%s” is ready"
                         : "The repair data of “%s” is gone",
              m->tv->name);
    }
    make_free(m);
}

static void make(TfVault *tv, int percent, bool quiet)
{
    Make *m = g_new0(Make, 1);
    m->tv = g_object_ref(tv);
    m->path = g_strdup(tv->path);
    m->packed = tv->packed;
    m->percent = percent;
    m->quiet = quiet;
    if (!activity_run(tv, percent ? "Updating the repair data" : "Removing the repair data",
                      quiet, m->path, make_work, make_done, m))
        make_free(m);
}

void repair_after_lock(TfVault *tv)
{
    /* If another TuxFS waits for the vault, that one will do it. */
    if (tv->repair && g_get_monotonic_time() > tv->wanted && !activity_running(tv))
        make(tv, tv->repair, true);
}

/* ---- the choice ----------------------------------------------------------------------- */

bool repair_can_choose(TfVault *tv)
{
    if (!tv->busy && !activity_running(tv))
        return true;
    toast("“%s” is still being worked on", tv->name);
    return false;
}

char *repair_about(TfVault *tv, bool *have)
{
    guint64 size = 0;
    gint64 made = 0;
    int percent = 0;
    if (tv->packed) {
        *have = pack_repair_percent(tv->path) > 0;
        return g_strdup("It becomes part of the vault's file.");
    }
    *have = repair_info(tv->path, &size, &percent, &made);
    g_autofree char *folder = repair_folder(tv->path), *shown = home_relative(folder);
    g_autofree char *when = format_time(made), *amount = format_size(size);
    return g_strdup_printf("It is kept in %s, so the vault itself stays exactly as other "
                           "programs expect it, and is brought up to date whenever the vault "
                           "gets locked.%s%s%s%s%s", shown, *have ? "\n\nLast updated: " : "",
                           *have ? when : "", *have ? ". Size: " : "", *have ? amount : "",
                           *have ? "." : "");
}

void repair_choose(TfVault *tv, int percent)
{
    if (percent == tv->repair)
        return;
    tv->repair = percent;
    vaults_save();
    tf_vault_changed(tv);
    /* An open packed vault gets it when it is locked and written. */
    if (!(tv->packed && tv->vault))
        make(tv, percent, false);
}

/* ======================================================================== */
/* Looking for damage, and repairing it                                     */
/* ======================================================================== */

typedef struct {
    TfVault      *tv;
    char         *path;
    bool          packed;
    int           mode, percent;
    RepairReport *report;
    GError       *error;
} Look;

static void look_free(Look *l)
{
    g_object_unref(l->tv);
    g_free(l->path);
    repair_report_free(l->report);
    g_clear_error(&l->error);
    g_free(l);
}

/* How many files a repair was meant for. */
static guint wanted(const Look *l)
{
    const RepairReport *r = l->report;
    return r->damaged + (l->mode & REPAIR_BRING_BACK ? r->missing : 0) +
           (l->mode & REPAIR_DOUBTFUL ? r->doubtful : 0);
}

static void look_work(const Progress *p, gpointer data)
{
    Look *l = data;
    if (l->packed) {
        int fd = open(l->path, (l->mode ? O_RDWR : O_RDONLY) | O_CLOEXEC);
        if (fd < 0) {
            g_set_error(&l->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "The vault's file cannot be %s.", l->mode ? "written" : "read");
            return;
        }
        l->report = repair_run_file(fd, l->mode, p, &l->error);
        if (l->report && l->mode && !fsync(fd))
            repair_renew(fd, l->report, p);
        close(fd);
        return;
    }
    l->report = repair_run(l->path, l->mode, p, &l->error);
    /* The repair data may be incomplete, or there are files it does not know yet. */
    if (l->report && l->mode && l->percent && !l->report->hopeless &&
        l->report->fixed == wanted(l))
        repair_update(l->path, l->percent, p, &l->error);
}

static void look(TfVault *tv, int mode);

static void look_answered(int response, unsigned checked, gpointer data)
{
    Look *l = data;
    /* The boxes in the order they were given, see below. */
    const bool missing = l->report->missing > 0;
    int mode = REPAIR_FIX;
    if (missing && checked & 1)
        mode |= REPAIR_BRING_BACK;
    if (l->report->doubtful && checked & (missing ? 2 : 1))
        mode |= REPAIR_DOUBTFUL;
    if (response == 1)
        look(l->tv, mode);
    look_free(l);
}

static char *name_list(const RepairReport *r)
{
    GString *s = g_string_new(NULL);
    for (guint i = 0; i < r->names->len; i++) {
        g_autofree char *line = display_name(r->names->pdata[i]);
        g_string_append_printf(s, "%s%s", i ? "\n" : "", line);
    }
    return g_string_free(s, FALSE);
}

static void tell_repaired(const Look *l, const char *names)
{
    const RepairReport *r = l->report;
    const guint n = wanted(l);
    g_autofree char *body = NULL;
    if (l->packed && r->fixed < n)
        body = g_strdup(r->hopeless ? "The file is too badly damaged."
                                    : "The file could not be written.");
    else if (!l->packed && r->fixed < n)
        body = g_strdup_printf("%u of %u files are as they were before.", r->fixed, n);
    else if (!l->packed && n)
        body = g_strdup_printf(n == 1 ? "The file is as it was before."
                                      : "All %u files are as they were before.", n);
    Question q = {.title = r->fixed < n ? "Not everything could be repaired"
                                        : "The vault is repaired",
                  .body = body, .labels = {"OK"}, .lines = *names ? names : NULL,
                  .lines_title = "Which files"};
    front_ask(&q, NULL, NULL);
}

static void look_done(bool cancelled, gpointer data)
{
    Look *l = data;
    RepairReport *r = l->report;
    if (cancelled || !r) {
        if (l->error && !cancelled)
            tell("The vault could not be checked", l->error->message);
        look_free(l);
        return;
    }
    guint found = r->damaged + r->missing;
    g_autoptr(GString) body = g_string_new(NULL);
    g_autofree char *names = name_list(r);
    if (l->mode) {
        tell_repaired(l, names);
        tf_vault_changed(l->tv);
        look_free(l);
        return;
    }
    if (!found && !r->bad_volumes) {
        g_string_append_printf(
            body, l->packed      ? "The file is exactly as it was written."
                  : r->doubtful ? "Nothing was found that is certain to be damage."
                                : "All %u protected files are exactly as they were.",
            r->files);
    } else if (!found) {
        g_string_append(body, "The vault itself is in good order. Some of its repair "
                              "data is damaged and has to be made anew.");
    } else {
        if (l->packed)
            g_string_append(body, "The vault's file is damaged. ");
        else if (r->damaged)
            g_string_append_printf(body, "%u file%s damaged. ", r->damaged,
                                   r->damaged == 1 ? " is" : "s are");
        if (r->missing)
            g_string_append_printf(body, "%u file%s gone. That is normal if another "
                                         "program deleted something from the vault. ",
                                   r->missing, r->missing == 1 ? " is" : "s are");
        g_string_append(body, !r->hopeless ? "All of it can be brought back."
                              : r->hopeless == found
                                  ? "The damage is more than the repair data can make "
                                    "up for."
                                  : "Some of it is beyond repair.");
    }
    if (r->doubtful)
        g_string_append_printf(
            body, "\n\n%u file%s different from what the repair data says, although %s time "
                  "is the same. Something has written to %s, or %s copied here. If you did "
                  "not change %s, %s damaged.",
            r->doubtful, r->doubtful == 1 ? " is" : "s are",
            r->doubtful == 1 ? "its" : "their", r->doubtful == 1 ? "it" : "them",
            r->doubtful == 1 ? "it was" : "they were", r->doubtful == 1 ? "it" : "them",
            r->doubtful == 1 ? "it is" : "they are");
    if (r->changed + r->added)
        g_string_append_printf(body, "\n\n%u file%s changed since the repair data was "
                                     "last updated, so nothing can be said about %s.",
                               r->changed + r->added, r->changed + r->added == 1 ? "" : "s",
                               r->changed + r->added == 1 ? "it" : "them");
    bool can = (found && r->hopeless < found) || (!found && r->bad_volumes) || r->doubtful;
    Question q = {.title = found || r->bad_volumes ? "Damage was found"
                           : r->doubtful ? "Some files are different" : "No damage was found",
                  .body = body->str,
                  .labels = {can ? "Not now" : "OK", can ? "Repair" : NULL},
                  .lines = *names ? names : NULL, .lines_title = "Which files"};
    int boxes = 0;
    if (can && r->missing) {
        q.checks[boxes++] = "Also bring back the files that are gone";
        q.checked = 1;
    }
    if (can && r->doubtful)
        q.checks[boxes] = "Also undo what may have been changed on purpose";
    front_ask(&q, look_answered, l);
}

static void look(TfVault *tv, int mode)
{
    Look *l = g_new0(Look, 1);
    l->tv = g_object_ref(tv);
    l->path = g_strdup(tv->path);
    l->packed = tv->packed;
    l->mode = mode;
    l->percent = tv->repair;
    if (!activity_run(tv, mode ? "Repairing the vault" : "Looking for damage", false,
                      mode ? l->path : NULL, look_work, look_done, l))
        look_free(l);
}

static void lock_answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (response == 1)
        leave_then(tv, repair_check);
}

void repair_check(TfVault *tv)
{
    bool have = tv->packed ? pack_repair_percent(tv->path) > 0
                           : repair_info(tv->path, NULL, NULL, NULL);
    if (!have) {
        tell("There is no repair data",
             "This vault has none, so damaged files cannot be repaired. Get them from a "
             "backup. For the future, choose “Repair data…” in the vault's menu.");
    } else if (tv->vault) {
        Question q = {.title = "The vault has to be locked for this",
                      .body = "Its files must not change while they are checked and repaired.",
                      .labels = {"Cancel", "Lock and check"}};
        front_ask(&q, lock_answered, g_object_ref(tv));
    } else if (repair_can_choose(tv)) {
        look(tv, REPAIR_LOOK);
    }
}

/* ======================================================================== */
/* From a folder to a file and back                                         */
/* ======================================================================== */

typedef struct {
    TfVault *tv;
    char    *from, *to, *name;
    char    *folder;                /* where the result goes */
    bool     unpack;
    int      repair;
    PackFound found;
    GError  *error;
} Move;

static void move_free(Move *m)
{
    g_object_unref(m->tv);
    g_free(m->from);
    g_free(m->to);
    g_free(m->folder);
    g_free(m->name);
    pack_found_clear(&m->found);
    g_clear_error(&m->error);
    g_free(m);
}

static void move_work(const Progress *p, gpointer data)
{
    Move *m = data;
    if (!m->unpack) {
        pack_create(m->from, m->to, m->name, m->repair, NULL, NULL, p, &m->error);
        return;
    }
    /* It may be a stick that is pulled out as soon as this is done. */
    Drive *drive = drive_open(m->folder);
    if (pack_extract(m->from, m->to, p, &m->found, &m->error)) {
        const int r = drive_finish(drive);
        if (r)
            g_set_error(&m->error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "The files could not be written completely: %s", g_strerror(-r));
    }
    drive_close(drive);
}

static void show_result(int response, unsigned checked, gpointer data)
{
    g_autofree char *path = data;
    if (response == 0)
        front_launch(path, LAUNCH_SHOW, false);
    else if (response == 1)
        vaults_add_path(path);
}

static void move_done(bool cancelled, gpointer data)
{
    Move *m = data;
    if (m->error && !cancelled) {
        tell(m->unpack ? "The vault was not unpacked" : "The file was not written",
             m->error->message);
    } else if (!m->error) {
        g_autofree char *where = home_relative(m->to);
        g_autofree char *about = g_strdup_printf(
            m->unpack
                ? "%s is a normal %s vault, which other programs can open as well. The "
                  "file was left as it is."
                : "%s holds a copy of the whole %s vault, as encrypted as before and "
                  "with the same password. The folder was left as it is.",
            where, vault_type_name(m->tv->type));
        bool damaged = m->found.damaged ||
                       (m->found.repair && m->found.repair->hopeless);
        g_autofree char *body = g_strconcat(
            about, damaged ? "\n\nThe file is damaged, so some of the vault may be missing."
                           : "", NULL);
        Question q = {.title = m->unpack ? "The vault is unpacked"
                                         : "The vault is in one file",
                      .body = body, .labels = {"Show it", "Add to the list", "OK"}};
        front_ask(&q, show_result, g_strdup(m->to));
    }
    move_free(m);
}

static void move_start(TfVault *tv, bool unpack, const char *to, int repair)
{
    Move *m = g_new0(Move, 1);
    m->tv = g_object_ref(tv);
    m->from = g_strdup(tv->path);
    m->to = g_strdup(to);
    m->folder = g_path_get_dirname(to);
    m->name = g_strdup(tv->name);
    m->unpack = unpack;
    m->repair = repair;
    if (!activity_run(tv, unpack ? "Unpacking the vault" : "Packing the vault", false,
                      m->folder, move_work, move_done, m))
        move_free(m);
}

typedef struct {
    TfVault *tv;
    int      repair;
} Packing;

static void pack_chosen(const char *path, gpointer data)
{
    Packing *p = data;
    if (path && !p->tv->vault && !p->tv->busy)
        move_start(p->tv, false, path, p->repair);
    g_object_unref(p->tv);
    g_free(p);
}

/* For a file or folder. */
static char *plain_name(TfVault *tv)
{
    return g_strdelimit(g_strdup(tv->name), "/", '-');
}

static void pack_answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (response != 1)
        return;
    Packing *p = g_new(Packing, 1);
    *p = (Packing){g_object_ref(tv), checked & 1 ? 10 : 0};
    g_autofree char *plain = plain_name(tv), *name = g_strconcat(plain, PACK_SUFFIX, NULL);
    front_choose_new_file("Save the vault as one file", name, pack_chosen, p);
}

void vault_to_file(TfVault *tv)
{
    Question q = {
        .title = "The whole vault in one file",
        .body = "That is handy for sending a vault to somebody, or for taking it along. "
                "It stays encrypted all the time. TuxFS opens such a file like any "
                "vault, and other programs can unpack it as a tar archive.",
        .labels = {"Cancel", "Choose a place…"},
        .checks = {"Add repair data (about 10 % larger)"},
        .checked = 1};
    front_ask(&q, pack_answered, g_object_ref(tv));
}

static void unpack_chosen(const char *parent, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (!parent || tv->vault || tv->busy)
        return;
    g_autofree char *name = plain_name(tv), *to = g_build_filename(parent, name, NULL);
    for (int n = 2; g_file_test(to, G_FILE_TEST_EXISTS) && n < 1000; n++) {
        g_free(to);
        to = g_strdup_printf("%s/%s %d", parent, name, n);
    }
    move_start(tv, true, to, 0);
}

void vault_to_folder(TfVault *tv)
{
    front_choose_folder("Where should the vault's folder go?", "Unpack here", unpack_chosen,
                        g_object_ref(tv));
}
