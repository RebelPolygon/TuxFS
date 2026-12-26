/* TuxFS - JPEG files as JPEG XL, which takes less space, and back.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * This is only done where nothing gets lost: a picture becomes a JPEG XL file if exactly the
 * same JPEG file can be made of that again, which is tried each time, and only such files
 * are turned back. All of it happens in memory. A file is not deleted before its successor
 * is safely stored. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

#include "files.h"
#include "front.h"
#include "play.h"

#define MAX_FILE    (512 << 20)
#define AT_ONCE     (256 << 20)     /* bytes, until the old files are deleted */
#define MOST_AT_ONCE 4              /* files; pictures.c limits how much memory they take */

typedef struct {
    TfVault   *tv;
    Vault     *vault;
    GPtrArray *paths;               /* at first all, then those that it works for */
    guint      others, newer;       /* for which it does not, see Outlook */
    guint64    size;                /* of all these files */
    bool       back, keep;
    /* Results */
    guint      done, not_smaller;
    guint64    before, after;       /* bytes, of those that are done */
    GPtrArray *problems;            /* texts */
} Convert;

static bool has_ending(const char *name, bool jxl)
{
    static const char *const jpeg[] = {"jpg", "jpeg", "jpe", "jfif", NULL};
    const char *dot = strrchr(name, '.');
    g_autofree char *end = dot && dot != name ? g_ascii_strdown(dot + 1, -1) : g_strdup("");
    return jxl ? g_str_equal(end, "jxl") : g_strv_contains(jpeg, end);
}

static Outlook outlook(Vault *v, const char *path, bool back, bool whole)
{
    VaultFile *f;
    if (vault_file_open(v, path, O_RDONLY, 0, &f))
        return WILL_NOT_WORK;
    Outlook o = back ? jxl_has_jpeg(f) : jpeg_fits_jxl(f, whole);
    vault_file_close(f);
    return o;
}

const char *files_can_convert(TfVault *tv, const GPtrArray *files, bool back)
{
    if (!tv->vault || vault_read_only(tv->vault) || !jxl_available())
        return NULL;
    /* Before the question, all of them are looked at. Here one is enough, and with very many
     * there may be no time for that. */
    const gint64 until = g_get_monotonic_time() + 200000;
    for (guint i = 0; i < files->len; i++) {
        const TfFile *f = files->pdata[i];
        if (S_ISREG(f->mode) && has_ending(f->name, back) &&
            (g_get_monotonic_time() > until || outlook(tv->vault, f->path, back, false)))
            return back ? "Convert back to JPEG…" : "Convert to JPEG XL…";
    }
    return NULL;
}

static void convert_free(Convert *c)
{
    g_ptr_array_unref(c->paths);
    g_ptr_array_unref(c->problems);
    vault_unref(c->vault);
    g_object_unref(c->tv);
    g_free(c);
}

/* ---- one file ----------------------------------------------------------------------------- */

/* "a.jpg" -> "a.jxl", "A.JPG" -> "A.JXL" */
static char *new_path(const char *path, bool back)
{
    const char *dot = strrchr(path, '.');
    const char *end = back ? "jpg" : "jxl";
    bool capital = g_ascii_isupper(dot[1]) && g_ascii_isupper(dot[2]);
    g_autofree char *ending = capital ? g_ascii_strup(end, -1) : g_strdup(end);
    return g_strdup_printf("%.*s.%s", (int)(dot - path), path, ending);
}

/* With the time and the mode of the old one. If the name is in use, it gets another one. */
static int store(Vault *v, const char *path, GBytes *data, const struct stat *like)
{
    g_autofree char *dir = vault_path_parent(path);
    g_autofree char *part =
        g_strdup_printf(".tuxfs-%08x%08x.part", g_random_int(), g_random_int());
    g_autofree char *temp = vault_path_join(dir, part);
    const struct timespec times[2] = {like->st_atim, like->st_mtim};
    gsize n;
    const void *p = g_bytes_get_data(data, &n);
    int r = vault_store(v, temp, p, n);
    r = r ? r : vault_chmod(v, temp, like->st_mode & 0777);
    r = r ? r : vault_utimens(v, temp, times);
    int renamed = r ? r : vault_rename(v, temp, path, RENAME_NOREPLACE);
    for (int i = 2; renamed == -EEXIST && i < 1000; i++) {
        g_autofree char *name = op_numbered_name(vault_path_name(path), false, i);
        g_autofree char *other = vault_path_join(dir, name);
        renamed = vault_rename(v, temp, other, RENAME_NOREPLACE);
    }
    if (renamed)
        vault_unlink(v, temp);
    return renamed;
}

typedef struct {
    char       *path;
    struct stat st;
} Old;

static void old_free(gpointer data)
{
    g_free(((Old *)data)->path);
    g_free(data);
}

static void problem(Convert *c, const char *path, const char *why)
{
    g_autofree char *name = display_name(vault_path_name(path));
    g_ptr_array_add(c->problems, g_strdup_printf("%s: %s", name, why));
}

/* Once the new files are on the disk, the old ones can go, if nobody changed them. */
static void delete_old(Convert *c, GPtrArray *old)
{
    struct stat now;
    int r = old->len ? vault_sync(c->vault) : 0;
    for (guint i = 0; i < old->len; i++) {
        const Old *o = old->pdata[i];
        int e = r ? r : vault_stat(c->vault, o->path, &now);
        if (!e && (now.st_size != o->st.st_size ||
                   now.st_mtim.tv_sec != o->st.st_mtim.tv_sec ||
                   now.st_mtim.tv_nsec != o->st.st_mtim.tv_nsec))
            problem(c, o->path, "It was changed in the meantime, so it is still there.");
        else if (e || (e = vault_unlink(c->vault, o->path)))
            problem(c, o->path, error_text(e));
    }
    g_ptr_array_set_size(old, 0);
}

typedef struct {
    struct stat st;                 /* of the old file */
    guint64     size;               /* of the new one, or 0 if there is none */
    char       *problem;            /* why; NULL if it would not be smaller */
} Result;

static void convert_one(const Convert *c, const char *path, Result *res)
{
    g_autoptr(GBytes) in = NULL, out = NULL;
    g_autoptr(GError) e = NULL;
    int r = vault_stat(c->vault, path, &res->st);
    if (!r)
        r = vault_load(c->vault, path, MAX_FILE, &in);
    if (!r)
        out = c->back ? jxl_to_jpeg(in, &e) : jxl_from_jpeg(in, &e);
    if (out && !c->back && g_bytes_get_size(out) >= g_bytes_get_size(in))
        return;
    if (out) {
        g_autofree char *to = new_path(path, c->back);
        r = store(c->vault, to, out, &res->st);
    }
    if (r || e)
        res->problem = g_strdup(e ? e->message : error_text(r));
    else
        res->size = g_bytes_get_size(out);
}

/* Several files are converted at the same time, as one keeps only some of the processor busy. */
typedef struct {
    Convert        *c;
    const Progress *p;
    GMutex          lock;           /* for all that follows, and the results in c */
    guint           next;           /* file */
    GPtrArray      *old;            /* to be deleted */
    guint64         waiting;        /* bytes of these */
    bool            stop;
} Crew;

static gpointer crew_member(gpointer data)
{
    Crew *w = data;
    Convert *c = w->c;
    g_mutex_lock(&w->lock);
    while (!w->stop && w->next < c->paths->len) {
        const char *path = c->paths->pdata[w->next++];
        Result r = {0};
        g_mutex_unlock(&w->lock);
        convert_one(c, path, &r);
        g_mutex_lock(&w->lock);
        if (r.size) {
            c->done++;
            c->before += (guint64)r.st.st_size;
            c->after += r.size;
        } else if (r.problem) {
            problem(c, path, r.problem);
        } else {
            c->not_smaller++;
        }
        if (r.size && !c->keep) {
            Old o = {g_strdup(path), r.st};
            g_ptr_array_add(w->old, g_memdup2(&o, sizeof o));
            w->waiting += (guint64)r.st.st_size;
        }
        if (w->waiting > AT_ONCE) {
            delete_old(c, w->old);
            w->waiting = 0;
        }
        g_free(r.problem);
        w->stop = !w->p->advance(w->p->data, (guint64)r.st.st_size) || w->stop;
    }
    g_mutex_unlock(&w->lock);
    return NULL;
}

static void convert_work(const Progress *p, gpointer data)
{
    Convert *c = data;
    Crew w = {.c = c, .p = p, .old = g_ptr_array_new_with_free_func(old_free)};
    GThread *others[MOST_AT_ONCE - 1];
    const guint n = CLAMP(g_get_num_processors() / 2, 1, MIN(MOST_AT_ONCE, c->paths->len));
    g_mutex_init(&w.lock);
    p->total(p->data, c->size);
    for (guint i = 0; i + 1 < n; i++)
        others[i] = g_thread_new("convert", crew_member, &w);
    crew_member(&w);
    for (guint i = 0; i + 1 < n; i++)
        g_thread_join(others[i]);
    delete_old(c, w.old);
    g_ptr_array_unref(w.old);
    g_mutex_clear(&w.lock);
}

/* ---- the result --------------------------------------------------------------------------- */

static void convert_done(bool cancelled, gpointer data)
{
    Convert *c = data;
    g_autofree char *before = format_size(c->before), *after = format_size(c->after);
    g_autoptr(GString) s = g_string_new(NULL);
    if (c->done && c->back)
        g_string_printf(s, c->done == 1 ? "The picture is a JPEG file again"
                                        : "%u pictures are JPEG files again", c->done);
    else if (c->done)
        g_string_printf(s, c->done == 1 ? "%s instead of %s for the same picture"
                                        : "%s instead of %s for the same pictures",
                        after, before);
    else
        g_string_assign(s, cancelled ? "Cancelled" : "Nothing was converted");
    if (c->not_smaller)
        g_string_append_printf(s, ". %u would not have become smaller, so %s as %s.",
                               c->not_smaller,
                               c->not_smaller == 1 ? "it stays" : "they stay",
                               c->not_smaller == 1 ? "it is" : "they are");
    if (c->problems->len) {
        g_ptr_array_add(c->problems, NULL);
        g_autofree char *lines = g_strjoinv("\n", (char **)c->problems->pdata);
        Question q = {.title = "Not everything could be converted", .body = s->str,
                      .labels = {"OK"}, .lines = lines};
        front_ask(&q, NULL, NULL);
    } else {
        toast("%s", s->str);
    }
    convert_free(c);
}

/* ---- the question ------------------------------------------------------------------------- */

static void answered(int response, unsigned checked, gpointer data)
{
    Convert *c = data;
    char n[32];
    if (response != 1 || c->tv->vault != c->vault) {
        convert_free(c);
        return;
    }
    c->keep = checked & 1;
    g_snprintf(n, sizeof n, c->paths->len == 1 ? "a picture" : "%u pictures", c->paths->len);
    g_autofree char *what = g_strdup_printf("Converting %s", n);
    if (!activity_run(c->tv, what, false, NULL, convert_work, convert_done, c))
        convert_free(c);
}

static void look_run(gpointer data)
{
    Convert *c = data;
    struct stat st;
    for (guint i = c->paths->len; i-- > 0;) {
        const char *path = c->paths->pdata[i];
        const Outlook o = vault_stat(c->vault, path, &st) || st.st_size > MAX_FILE
                              ? WILL_NOT_WORK : outlook(c->vault, path, c->back, true);
        if (o == WILL_WORK) {
            c->size += (guint64)st.st_size;
            continue;
        }
        g_ptr_array_remove_index(c->paths, i);
        if (o == NEEDS_NEWER)
            c->newer++;
        else
            c->others++;
    }
}

static void look_done(gpointer data)
{
    Convert *c = data;
    const guint n = c->paths->len;
    g_autofree char *title = NULL, *body = NULL;
    g_autoptr(GString) others = g_string_new(NULL);
    if (c->tv->vault != c->vault) {
        convert_free(c);
        return;
    }
    if (c->others)
        g_string_append_printf(
            others,
            c->back ? "%u of the selected files %s damaged, or not made from a JPEG file. That "
                      "leaves no way back without loss, so %s."
                    : "%u of the selected files %s damaged, too large, or of a kind that JPEG XL "
                      "cannot take up without loss, so %s.",
            c->others, c->others == 1 ? "is" : "are",
            c->others == 1 ? "it stays as it is" : "they stay as they are");
    if (c->newer)
        g_string_append_printf(
            others, "%sFor %u of the selected files, version 0.13 or newer of the library libjxl "
                    "is needed. An older one may make a slightly different JPEG file, so %s.",
            others->len ? "\n\n" : "", c->newer,
            c->newer == 1 ? "it stays as it is" : "they stay as they are");
    if (!n) {
        tell("Nothing can be converted", others->str);
        convert_free(c);
        return;
    }
    const char *keep = c->back ? n == 1 ? "Keep the JPEG XL file, too"
                                        : "Keep the JPEG XL files, too"
                       : n == 1 ? "Keep the JPEG file, too" : "Keep the JPEG files, too";
    if (n == 1)
        title = g_strdup(c->back ? "Convert the picture back to JPEG?"
                                 : "Convert the picture to JPEG XL?");
    else
        title = g_strdup_printf(c->back ? "Convert %u pictures back to JPEG?"
                                        : "Convert %u pictures to JPEG XL?", n);
    body = g_strconcat(
        c->back && n == 1 ? "This gives exactly the file that was there before the conversion, "
                            "byte for byte. It needs more space."
        : c->back ? "This gives exactly the files that were there before the conversion, byte "
                    "for byte. They need more space."
                : "That usually takes about 20 % less space, for exactly the same picture. "
                  "Each time, TuxFS tries whether the original file can be made again, byte "
                  "for byte, before it replaces it.\n\nNot every program can show JPEG XL "
                  "files.", others->len ? "\n\n" : "", others->str, NULL);
    Question q = {.title = title, .body = body, .labels = {"Cancel", "Convert"},
                  .checks = {keep},
                  .about = c->vault};
    front_ask(&q, answered, c);
}

void files_convert(TfVault *tv, const GPtrArray *files, bool back)
{
    if (!tv->vault || vault_read_only(tv->vault))
        return;
    Convert *c = g_new0(Convert, 1);
    c->tv = g_object_ref(tv);
    c->vault = vault_ref(tv->vault);
    c->back = back;
    c->paths = g_ptr_array_new_with_free_func(g_free);
    c->problems = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < files->len; i++) {
        const TfFile *f = files->pdata[i];
        if (S_ISREG(f->mode) && has_ending(f->name, back))
            g_ptr_array_add(c->paths, g_strdup(f->path));
    }
    run_async(look_run, look_done, c);
}
