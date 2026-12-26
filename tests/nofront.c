/* TuxFS - a front end that has nothing to show, for tools that use the shared part.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>

#include "nofront.h"

int nofront_said;                   /* results that were told, and questions denied */
int nofront_hidden;                 /* how often the window went away */
void (*nofront_end)(void);

void front_start(GApplication *app) {}
void front_show(void) {}
void front_hide(void) { nofront_hidden++; }
void front_token(const char *token) {}
void front_prefs(void) {}
bool front_has_dialogs(void) { return false; }
bool front_has_focus(void) { return true; }
void front_settings_changed(void) {}
void front_end(void)
{
    if (nofront_end)
        nofront_end();
}
void front_hold_session(const char *why, bool work) {}

void front_toast(const char *text)
{
    puts(text);
    nofront_said++;
}

/* The answer to all questions is $ANSWER, with $CHECKED for the boxes. */
gpointer front_ask(const Question *q, AnswerFunc func, gpointer data)
{
    const char *answer = g_getenv("ANSWER"), *checked = g_getenv("CHECKED");
    const int response = answer ? atoi(answer) : -1;
    printf("%s\n%s\n%s\n", q->title, q->body ? q->body : "", q->lines ? q->lines : "");
    nofront_said += !func || response < 1;
    if (func)
        func(response, checked ? (unsigned)atoi(checked) : q->checked, data);
    return NULL;
}

void front_withdraw(gpointer question) {}

void front_choose_folder(const char *title, const char *button, ChosenFunc func, gpointer data)
{
    func(NULL, data);
}

void front_choose_new_file(const char *title, const char *name, ChosenFunc func, gpointer data)
{
    func(NULL, data);
}

void front_select(TfVault *tv) {}
void front_retry(TfVault *tv, VaultOpenFlags flags) {}
void front_form(Form form, TfVault *tv) {}
void front_launch(const char *path, LaunchHow how, bool writable) {}
void front_vault_locked(const Vault *vault) {}
bool front_unsaved(TfVault *tv) { return false; }
char *front_unsaved_name(TfVault *tv) { return g_strdup(""); }

void front_save(TfVault *tv, SavedFunc func, gpointer data)
{
    func(true, data);
}

bool front_rescue(TfVault *tv, char **kept)
{
    *kept = NULL;
    return true;
}

void front_activity_begin(ActivityView *a) {}
void front_activity_update(ActivityView *a) {}
void front_activity_end(ActivityView *a) {}
void front_progress(int percent) {}
gpointer front_thumbnail(Vault *v, const char *path, FileKind kind, int size) { return NULL; }
void front_thumbnail_free(gpointer thumb) {}
GBytes *front_turned_png(GBytes *file, int quarters, GError **error) { return NULL; }
