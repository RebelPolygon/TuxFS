/* TuxFS - what can be done with a vault, and what there is to say about it.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "files.h"
#include "front.h"

/* ======================================================================== */
/* Errors                                                                    */
/* ======================================================================== */

bool vault_can_overrule(const GError *error)
{
    return g_error_matches(error, VAULT_ERROR, VAULT_ERROR_IN_USE) ||
           g_error_matches(error, VAULT_ERROR, VAULT_ERROR_REPLACED) ||
           g_error_matches(error, VAULT_ERROR, VAULT_ERROR_SINGLE_CLIENT) ||
           g_error_matches(error, VAULT_ERROR, VAULT_ERROR_ROLLED_BACK);
}

typedef struct {
    TfVault       *tv;
    VaultOpenFlags flags;
} Retry;

static void retry_answered(int response, unsigned checked, gpointer data)
{
    Retry *r = data;
    if (response == 1)
        front_retry(r->tv, r->flags);
    g_object_unref(r->tv);
    g_free(r);
}

void vault_tell_error(TfVault *tv, const GError *error)
{
    if (!vault_can_overrule(error)) {
        g_autofree char *title = g_strdup_printf("Problem with “%s”", tv->name);
        tell(title, error->message);
        return;
    }
    if (error->code == VAULT_ERROR_IN_USE) {
        vault_offer_handover(tv);
        return;
    }
    bool replaced = error->code == VAULT_ERROR_REPLACED;
    bool older = error->code == VAULT_ERROR_ROLLED_BACK;
    Retry *r = g_new(Retry, 1);
    r->tv = g_object_ref(tv);
    r->flags = replaced ? VAULT_OPEN_ACCEPT_REPLACED
               : older  ? VAULT_OPEN_ACCEPT_OLDER : VAULT_OPEN_UNBIND_CLIENT;
    Question q = {.title = replaced ? "This is a different vault"
                           : older  ? "This vault is older than last time"
                                    : "This vault belongs to one computer",
                  .body = error->message, .labels = {"Cancel", "Open anyway"},
                  .destructive = true};
    front_ask(&q, retry_answered, r);
}

static void say_error(TfVault *tv, GError *error, gpointer data)
{
    if (error)
        vault_tell_error(tv, error);
}

bool vault_is_there(TfVault *tv)
{
    return tv->packed ? g_file_test(tv->path, G_FILE_TEST_IS_REGULAR)
                      : vault_detect(tv->path) != VAULT_UNKNOWN;
}

/* ======================================================================== */
/* As a folder, for other programs                                           */
/* ======================================================================== */

static void mounted(TfVault *tv, GError *error, gpointer data)
{
    if (error)
        vault_tell_error(tv, error);
    else if (tv->mount)
        front_launch(mount_folder(tv->mount), LAUNCH_OPEN, true);
}

void vault_open_folder(TfVault *tv)
{
    if (tv->mount)
        mounted(tv, NULL, NULL);
    else if (settings.allow_mount)
        tf_vault_mount(tv, mounted, NULL);
}

static void force_unmount(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (response == 1)
        tf_vault_unmount(tv, true, say_error, NULL);
}

static void unmounted(TfVault *tv, GError *error, gpointer data)
{
    if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_BUSY) || !tv->mount) {
        say_error(tv, error, NULL);
        return;
    }
    /* Names what keeps the folder busy, as "device is busy" helps nobody. */
    g_auto(GStrv) users = mount_users(tv->mount);
    g_autofree char *names = g_strjoinv(", ", users);
    g_autofree char *title =
        g_strdup_printf("“%s” is in use by other programs", tv->name);
    g_autofree char *body = g_strdup_printf(
        "%s %s files open in the mounted folder. Close them there first. Going on anyway "
        "takes them away from there, and unsaved work may be lost.",
        *names ? names : "Another program", has_or_have(names));
    Question q = {.title = title, .body = body, .labels = {"Cancel", "Unmount anyway"},
                  .destructive = true};
    front_ask(&q, force_unmount, g_object_ref(tv));
}

typedef struct {
    TfVault *tv;
    char    *path;
} OpenWith;

static void open_with_answered(int response, unsigned checked, gpointer data)
{
    OpenWith *o = data;
    if (response == 1 && checked != settings.traces_known) {
        settings.traces_known = checked;
        settings_save();
    }
    if (response == 1 && o->tv->vault)
        opened_add(o->tv, o->path);
    g_object_unref(o->tv);
    g_free(o->path);
    g_free(o);
}

void vault_open_file(TfVault *tv, const char *path)
{
    if (!settings.allow_open_with || !tv->vault)
        return;
    OpenWith *o = g_new(OpenWith, 1);
    *o = (OpenWith){g_object_ref(tv), g_strdup(path)};
    if (settings.traces_known) {
        open_with_answered(1, 1, o);
        return;
    }
    Question q = {
        .title = "Open this with another program?",
        .body = "For that, this one file can be used by all your programs until the one you "
                "choose has ended. The rest of the vault stays hidden from them. Other "
                "programs may leave traces outside of the vault, such as temporary copies or "
                "names in a list of recent files.",
        .labels = {"Cancel", "Open"},
        .checks = {"I know that, do not tell me again"},
        .about = tv->vault};
    front_ask(&q, open_with_answered, o);
}

/* ======================================================================== */
/* Actions                                                                   */
/* ======================================================================== */

static void act_lock(TfVault *tv)
{
    leave(&tv, 1, LEAVE_STAY);
}

static void act_unmount(TfVault *tv)
{
    tf_vault_unmount(tv, false, unmounted, NULL);
}

static void act_show_encrypted(TfVault *tv)
{
    front_launch(tv->path, tv->packed ? LAUNCH_SHOW : LAUNCH_OPEN, true);
}

static void act_check(TfVault *tv)
{
    char *root[] = {(char *)"/", NULL};
    activity_start(OP_CHECK, tv, root, NULL, NULL, "Checking the vault");
}

static void act_accept(TfVault *tv)
{
    if (!tv->vault)
        return;
    vault_accept_state(tv->vault);
    tf_vault_changed(tv);
    folders_refresh(tv->vault);
}

static void act_rename(TfVault *tv)
{
    front_form(FORM_RENAME, tv);
}

static void act_password(TfVault *tv)
{
    front_form(FORM_PASSWORD, tv);
}

static void act_recovery(TfVault *tv)
{
    front_form(FORM_RECOVERY, tv);
}

static void act_reset(TfVault *tv)
{
    front_form(FORM_RESET, tv);
}

static void act_repair_data(TfVault *tv)
{
    if (repair_can_choose(tv))
        front_form(FORM_REPAIR_DATA, tv);
}

static void act_forget_key(TfVault *tv)
{
    vault_forget_key(tv);
    toast("The saved key was removed from the keyring");
}

/* Whether nobody works with it, and nothing would be lost. Else that is said. */
static bool can_remove(TfVault *tv)
{
    if (!vault_claim(tv, NULL)) {
        g_autofree char *title = g_strdup_printf("“%s” is in use in the other TuxFS window",
                                                 tv->name);
        tell(title, "Lock it there first.");
        return false;
    }
    const bool changes = tv->packed && packed_state(tv->id, tv->type) != PACKED_NOTHING;
    vault_release(tv);
    if (changes)
        tell("This vault has changes that are not in its file yet",
             "Unlock and lock it once, so that they get there.");
    return !changes;
}

static void remove_answered(int response, unsigned checked, gpointer data)
{
    g_autoptr(TfVault) tv = data;
    if (response == 1 && !tv->vault && !tv->busy && can_remove(tv))
        vaults_remove(tv);
}

static void act_remove(TfVault *tv)
{
    if (!can_remove(tv))
        return;
    g_autofree char *title = g_strdup_printf("Remove “%s” from the list?", tv->name);
    g_autofree char *where = home_relative(tv->path);
    g_autofree char *body = g_strdup_printf(
        "The encrypted files in %s are not touched. You can add the vault again "
        "at any time.", where);
    Question q = {.title = title, .body = body, .labels = {"Cancel", "Remove from list"}};
    front_ask(&q, remove_answered, g_object_ref(tv));
}

static const struct {
    const char *name;
    void      (*func)(TfVault *tv);     /* NULL: it is turned on or off */
    size_t      flag;                   /* then: the offset of a bool */
} actions[] = {
    {"lock", act_lock, 0},
    {"mount", vault_open_folder, 0},
    {"open-folder", vault_open_folder, 0},
    {"unmount", act_unmount, 0},
    {"take-back", opened_end_all, 0},
    {"show-encrypted", act_show_encrypted, 0},
    {"check", act_check, 0},
    {"accept", act_accept, 0},
    {"rename", act_rename, 0},
    {"password", act_password, 0},
    {"recovery", act_recovery, 0},
    {"reset", act_reset, 0},
    {"repair-data", act_repair_data, 0},
    {"repair", repair_check, 0},
    {"pack", vault_to_file, 0},
    {"unpack", vault_to_folder, 0},
    {"forget-key", act_forget_key, 0},
    {"remove", act_remove, 0},
    {"open-at-start", NULL, offsetof(TfVault, open_at_start)},
    {"read-only", NULL, offsetof(TfVault, read_only)},
    {"mount-on-unlock", NULL, offsetof(TfVault, mount_on_unlock)},
};

const char *vault_action_name(guint i)
{
    return i < G_N_ELEMENTS(actions) ? actions[i].name : NULL;
}

bool vault_action_is_on(TfVault *tv, const char *name, bool *on)
{
    for (size_t i = 0; i < G_N_ELEMENTS(actions); i++)
        if (g_str_equal(name, actions[i].name) && !actions[i].func) {
            *on = *(bool *)((char *)tv + actions[i].flag);
            return true;
        }
    return false;
}

void vault_act(TfVault *tv, const char *name)
{
    for (size_t i = 0; i < G_N_ELEMENTS(actions); i++) {
        if (!g_str_equal(name, actions[i].name))
            continue;
        if (actions[i].func) {
            actions[i].func(tv);
            return;
        }
        bool *flag = (bool *)((char *)tv + actions[i].flag);
        *flag = !*flag;
        vaults_save();
        tf_vault_changed(tv);
    }
}

GArray *vault_actions(TfVault *tv)
{
    GArray *a = g_array_new(FALSE, FALSE, sizeof(VaultAction));
    const VaultAction line = {0};
#define ADD(...) g_array_append_vals(a, &(VaultAction){__VA_ARGS__}, 1)
#define LINE() (a->len ? g_array_append_vals(a, &line, 1) : a)
    if (tv->vault) {
        if (settings.allow_mount && !tv->mount)
            ADD("mount", "Mount as a folder");
        if (tv->mount) {
            ADD("open-folder", "Open mounted folder");
            ADD("unmount", "Unmount");
        }
        ADD("check", "Check for damage…");
        ADD("lock", "Lock");
    }
    LINE();
    if (settings.allow_mount)
        ADD("mount-on-unlock", "Mount when unlocked", true, tv->mount_on_unlock);
    ADD("open-at-start", "Unlock when TuxFS starts", true, tv->open_at_start);
    if (!tv->vault)
        ADD("read-only", "Open read-only", true, tv->read_only);
    LINE();
    ADD("password", "Change password…");
    if (tv->type == VAULT_GOCRYPTFS)
        ADD("recovery", "Show recovery key…");
    if (tv->has_saved_key)
        ADD("forget-key", "Forget the saved key");
    LINE();
    ADD("repair-data", "Repair data…");
    if (!tv->vault)
        ADD(tv->packed ? "unpack" : "pack",
            tv->packed ? "Unpack into a folder…" : "Save as one file…");
    LINE();
    ADD("rename", "Rename the vault…");
    ADD("show-encrypted", tv->packed ? "Show the file" : "Show encrypted files");
    if (!tv->vault)
        ADD("remove", "Remove from list…");
#undef ADD
#undef LINE
    return a;
}

/* ======================================================================== */
/* Notes                                                                     */
/* ======================================================================== */

static void note_free(gpointer data)
{
    g_free(((VaultNote *)data)->text);
    g_free(data);
}

static VaultNote *add_note(GPtrArray *a, NoteKind kind, char *text)
{
    VaultNote *n = g_new0(VaultNote, 1);
    n->kind = kind;
    n->text = text;
    g_ptr_array_add(a, n);
    return n;
}

static void add_button(VaultNote *n, const char *action, const char *label)
{
    int i = n->actions[0] ? 1 : 0;
    n->actions[i] = action;
    n->labels[i] = label;
}

GPtrArray *vault_notes(TfVault *tv)
{
    GPtrArray *a = g_ptr_array_new_with_free_func(note_free);
    if (!tv->vault)
        return a;
    if (tv->mount) {
        g_autofree char *where = home_relative(mount_folder(tv->mount));
        VaultNote *n = add_note(a, NOTE_MOUNTED, g_strdup_printf(
            "Other programs can use this vault as the folder %s", where));
        add_button(n, "open-folder", "Open folder");
        add_button(n, "unmount", "Unmount");
    }
    if (tv->opened->len) {
        g_autofree char *names = opened_names(tv);
        VaultNote *n = add_note(a, NOTE_MOUNTED, g_strdup_printf(
            tv->opened->len == 1 ? "Other programs can use %s until it is closed there"
                                 : "Other programs can use %s until these are closed there",
            names));
        add_button(n, "take-back", "End now");
    }
    int unwritten = vault_unwritten(tv->vault);
    if (unwritten)
        add_note(a, NOTE_UNWRITTEN, g_strdup_printf(
            "The last changes could not be written: %s. TuxFS keeps them in memory and "
            "tries again.", g_strerror(-unwritten)));
    if (vault_damage_count(tv->vault)) {
        g_autofree char *why = vault_last_damage(tv->vault);
        g_autofree char *shown = display_name(why ? why : "");
        bool older = vault_rolled_back(tv->vault);
        VaultNote *n = add_note(a, older ? NOTE_OLDER : NOTE_DAMAGED, g_strdup_printf(
            older ? "Parts of this vault are older than when it was last open "
                    "here, as after restoring a backup. %s."
                  : "Parts of this vault are damaged or were tampered with. %s.", shown));
        add_button(n, "check", "Check everything");
        if (older)
            add_button(n, "accept", "Accept as it is");
        else if (tv->repair)
            add_button(n, "repair", "Repair…");
    }
    return a;
}
