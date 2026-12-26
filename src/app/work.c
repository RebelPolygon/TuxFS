/* TuxFS - creating vaults, passwords, recovery keys: the work behind the forms.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#include "app.h"
#include "core/crypto.h"
#include "front.h"

static char *secret_dup(const char *s)
{
    return s ? strcpy(secret_new(strlen(s) + 1), s) : NULL;
}

static void secret_str_free(char *s)
{
    if (s)
        secret_free(s, strlen(s) + 1);
}

static void wipe_and_free(char *s)
{
    if (s)
        wipe(s, strlen(s));
    g_free(s);
}

/* ======================================================================== */
/* How good a password is                                                    */
/* ======================================================================== */

/* A rough guess in bits, meant to stop people from choosing "hunter2", not to
 * be exact: runs and sequences count little, known passwords hardly at all. */
static double password_bits(const char *pw)
{
    static const char *const common[] = {
        "password", "passwort", "123456", "qwerty", "qwertz", "azerty",
        "letmein", "welcome", "admin", "iloveyou", "monkey", "dragon",
        "football", "baseball", "sunshine", "princess", "secret", "master",
        "hunter", "shadow", "superman", "batman", "trustno1", "abc123",
        "starwars", "changeme", "hallo", "login", "tuxfs", "vault"};
    bool lower = false, upper = false, digit = false, other = false, wide = false;
    double chars = 0;
    gunichar prev = 0;
    for (const char *p = pw; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        lower |= c >= 'a' && c <= 'z';
        upper |= c >= 'A' && c <= 'Z';
        digit |= c >= '0' && c <= '9';
        other |= c < 128 && !g_ascii_isalnum((char)c);
        wide |= c >= 128;
        chars += c == prev || c == prev + 1 || c + 1 == prev ? 0.25 : 1;
        prev = c;
    }
    double pool = lower * 26 + upper * 26 + digit * 10 + other * 33 + wide * 100;
    double bits = pool ? chars * log2(pool) : 0;
    g_autofree char *low = g_ascii_strdown(pw, -1);
    for (size_t i = 0; i < G_N_ELEMENTS(common); i++)
        if (strstr(low, common[i]))
            bits -= MIN(bits, (double)strlen(common[i]) * 4.5);
    wipe(low, strlen(low));
    return bits;
}

const char *password_judge(const char *password, double *part, PasswordLevel *level)
{
    double bits = password_bits(password);
    *part = *password ? CLAMP(bits / 100, 0.05, 1) : 0;
    *level = bits < 40 ? PASSWORD_WEAK : bits < 60 ? PASSWORD_FAIR : PASSWORD_GOOD;
    return !*password  ? "Use several words or a long phrase"
           : bits < 40 ? "Weak: easy to guess"
           : bits < 60 ? "Fair"
           : bits < 85 ? "Good" : "Strong";
}

/* ======================================================================== */
/* Creating a vault                                                          */
/* ======================================================================== */

typedef struct {
    VaultCreateOptions o;
    char    *cipher, *dir, *password;
    char    *file, *name;           /* dir is only for making it, then */
    int      repair;
    bool     made_dir, save_key;
    VaultKey key;
    char    *recovery;
    GError  *error;
    MadeFunc func;
    gpointer data;
} Creation;

char *vault_place(const char *folder, const char *name, bool packed)
{
    g_autofree char *plain = g_strdelimit(g_strstrip(g_strdup(name)), "/", '-');
    if (!*plain || g_str_equal(plain, ".") || g_str_equal(plain, ".."))
        return NULL;
    g_autofree char *base = g_strconcat(plain, packed ? PACK_SUFFIX : "", NULL);
    return g_build_filename(folder, base, NULL);
}

static void create_run(gpointer data)
{
    Creation *c = data;
    if (c->error)
        return;
    if (g_mkdir_with_parents(c->dir, 0755) && errno != EEXIST) {
        g_set_error(&c->error, G_IO_ERROR, g_io_error_from_errno(errno),
                    "The folder could not be created: %s.", g_strerror(errno));
        return;
    }
    c->o.cipher = c->cipher;
    if (vault_create(c->dir, &c->o, c->password, &c->key, &c->error)) {
        VaultSecret s = {.key = c->key.data, .key_len = c->key.len};
        if (c->o.type == VAULT_GOCRYPTFS)
            c->recovery = vault_recovery_key(c->dir, &s, NULL);
        if (c->file)
            pack_create(c->dir, c->file, c->name, c->repair, NULL, NULL, NULL, &c->error);
    } else if (c->made_dir) {
        g_rmdir(c->dir);
    } else if (g_error_matches(c->error, G_IO_ERROR, G_IO_ERROR_NOT_EMPTY)) {
        g_clear_error(&c->error);
        g_set_error_literal(&c->error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "There is already a folder with this name, with something in it.");
    }
    if (c->file)
        packed_remove(g_steal_pointer(&c->dir));
}

static void created_and_open(TfVault *tv, GError *error, gpointer data)
{
    if (error)
        vault_tell_error(tv, error);
}

static void create_done(gpointer data)
{
    Creation *c = data;
    TfVault *tv = NULL;
    if (!c->error) {
        tv = g_object_ref(vaults_add(c->file ? c->file : c->dir, c->o.type, c->file != NULL,
                                     c->name));
        tv->repair = c->repair;
        vaults_save();
        front_select(tv);
        tf_vault_unlock_with_key(tv, &c->key, c->save_key, created_and_open, NULL);
    }
    c->func(tv, c->error ? NULL : c->recovery, c->error, c->data);
    g_clear_object(&tv);
    g_clear_error(&c->error);
    g_free(c->cipher);
    g_free(c->dir);
    g_free(c->file);
    g_free(c->name);
    secret_str_free(c->password);
    vault_key_clear(&c->key);
    wipe_and_free(c->recovery);
    g_free(c);
}

void vault_make(const NewVault *n, MadeFunc func, gpointer data)
{
    Creation *c = g_new0(Creation, 1);
    g_autofree char *path = vault_place(n->folder, n->name, n->packed);
    c->func = func;
    c->data = data;
    c->name = g_strstrip(g_strdup(n->name));
    if (!path)
        g_set_error_literal(&c->error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            *c->name ? "This name cannot be used for a file."
                                     : "Please give the vault a name.");
    else if (n->packed && g_file_test(path, G_FILE_TEST_EXISTS))
        g_set_error_literal(&c->error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "There is already a file with this name.");
    if (!c->error) {
        c->file = n->packed ? g_strdup(path) : NULL;
        c->dir = c->file ? packed_new_place() : g_steal_pointer(&path);
        c->made_dir = !g_file_test(c->dir, G_FILE_TEST_EXISTS);
    }
    c->repair = n->repair;
    c->password = secret_dup(n->password);
    c->o.type = n->type;
    c->o.plaintext_names = n->type == VAULT_GOCRYPTFS && n->plaintext_names;
    c->cipher = g_strdup(n->cipher);
    c->save_key = n->save_key && settings.allow_saved_keys;
    run_async(create_run, create_done, c);
}

/* ======================================================================== */
/* Work on the configuration of a vault                                      */
/* ======================================================================== */

typedef struct {
    TfVault *tv;
    char    *dir, *old, *recovery, *password;   /* the last three: locked memory */
    char    *id, *name;
    char    *file;                  /* a packed vault that is locked, else NULL */
    int      repair;
    char    *notice;
    bool     store_key;
    char    *result;
    GError  *error, *key_error;
    WorkFunc func;
    gpointer data;
} Work;

static Work *work_new(TfVault *tv, WorkFunc func, gpointer data)
{
    Work *w = g_new0(Work, 1);
    w->tv = g_object_ref(tv);
    w->dir = tf_vault_dir(tv);
    w->file = tv->packed && !tv->vault ? g_strdup(tv->path) : NULL;
    w->repair = tv->repair;
    w->id = g_strdup(tv->id);
    w->name = g_strdup(tv->name);
    w->func = func;
    w->data = data;
    return w;
}

/* Tells whoever asked for it. */
static void work_end(Work *w)
{
    if (!w->error && w->notice)
        tell(w->name, w->notice);
    w->func(w->tv, w->result, w->error, w->data);
    g_object_unref(w->tv);
    secret_str_free(w->old);
    secret_str_free(w->recovery);
    secret_str_free(w->password);
    wipe_and_free(w->result);
    g_free(w->dir);
    g_free(w->id);
    g_free(w->name);
    g_free(w->file);
    g_free(w->notice);
    g_clear_error(&w->error);
    g_clear_error(&w->key_error);
    g_free(w);
}

/* Around something that changes the config of a packed vault: the file has to be
 * unpacked and written anew. */
static bool unpack(Work *w, const VaultSecret *secret)
{
    VaultKey key = {0};
    bool damaged = false;
    bool ok = !w->file || packed_prepare(w->file, w->id, w->name, secret,
                                         secret ? &key : NULL, NULL, &damaged,
                                         &w->notice, &w->error);
    vault_key_clear(&key);
    if (ok && damaged) {
        packed_finish(w->file, w->id, w->name, w->repair, NULL, NULL, NULL);
        g_clear_pointer(&w->notice, g_free);
        g_set_error_literal(&w->error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                            "This file is damaged, so nothing in it can be changed. Unpack "
                            "what is left of it into a folder first.");
        return false;
    }
    return ok;
}

static void pack(Work *w)
{
    GError *e = NULL;
    if (w->file && !packed_finish(w->file, w->id, w->name, w->repair, NULL, &w->notice, &e)) {
        g_clear_error(&w->error);
        w->error = e;
    }
}

/* ---- the recovery key --------------------------------------------------------------- */

static void recovery_run(gpointer data)
{
    Work *w = data;
    VaultSecret s = {.password = w->old};
    char *dir = w->file ? packed_config(w->file, w->id, &w->error) : g_strdup(w->dir);
    if (!dir)
        return;
    w->result = vault_recovery_key(dir, &s, &w->error);
    if (w->file)
        packed_remove(dir);
    else
        g_free(dir);
}

static void recovery_done(gpointer data)
{
    work_end(data);
}

void vault_ask_recovery_key(TfVault *tv, const char *password, WorkFunc func, gpointer data)
{
    Work *w = work_new(tv, func, data);
    w->old = secret_dup(password);
    run_async(recovery_run, recovery_done, w);
}

/* ---- another password ------------------------------------------------------------------ */

static void no_saved_key(TfVault *tv)
{
    tv->has_saved_key = false;
    vaults_save();
    tf_vault_changed(tv);
}

static void change_run(gpointer data)
{
    Work *w = data;
    VaultSecret s = {.password = w->old};
    VaultKey key = {0};
    if (!unpack(w, &s))
        return;
    if (vault_change_password(w->dir, &s, w->password, w->store_key ? &key : NULL,
                              &w->error) && w->store_key)
        keyring_store(w->id, w->name, key.data, key.len, &w->key_error);
    vault_key_clear(&key);
    pack(w);
}

static void change_done(gpointer data)
{
    Work *w = data;
    if (!w->error && w->key_error) {
        no_saved_key(w->tv);
        toast("Password changed. The new key was not saved: %s", w->key_error->message);
    } else if (!w->error) {
        toast("The password was changed");
    }
    work_end(w);
}

void vault_set_password(TfVault *tv, const char *old, const char *password, WorkFunc func,
                        gpointer data)
{
    Work *w = work_new(tv, func, data);
    w->old = secret_dup(old);
    w->password = secret_dup(password);
    w->store_key = tv->has_saved_key && settings.allow_saved_keys;
    run_async(change_run, change_done, w);
}

static void reset_run(gpointer data)
{
    Work *w = data;
    if (!unpack(w, NULL))
        return;
    vault_reset_password(w->dir, w->recovery, w->password, &w->error);
    pack(w);
}

static void reset_done(gpointer data)
{
    Work *w = data;
    if (!w->error) {
        if (w->tv->has_saved_key)   /* derived from the old password */
            no_saved_key(w->tv);
        toast("The new password is set");
    }
    work_end(w);
}

void vault_reset_with_key(TfVault *tv, const char *recovery_key, const char *password,
                          WorkFunc func, gpointer data)
{
    Work *w = work_new(tv, func, data);
    w->recovery = secret_dup(recovery_key);
    w->password = secret_dup(password);
    run_async(reset_run, reset_done, w);
}
