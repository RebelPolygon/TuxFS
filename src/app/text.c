/* TuxFS - texts: between bytes and characters, loading, saving, and saving in need.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <string.h>

#include "files.h"

#define MAX_TEXT    (16 << 20)
/* Text widgets take ages for the layout of extremely long lines, and already of long ones
 * if there is no place in them where they could be wrapped. */
#define MAX_LINE    300000
#define MAX_WORD    5000
#define PIECE       2000

typedef enum { ENC_UTF8, ENC_UTF8_BOM, ENC_UTF16LE, ENC_UTF16BE, ENC_LATIN1,
               ENC_CP1252 } Encoding;

static const char *const encoding_names[] = {
    "UTF-8", "UTF-8 with BOM", "UTF-16 LE", "UTF-16 BE", "Latin 1", "Windows-1252"};

struct TextPrivate {
    int         refs;               /* the owner, and work in the background */
    Encoding    encoding;
    struct stat st;                 /* of the file as loaded or saved last */
    TextFile   *file;               /* NULL once it was given up */
};

/* ---- between bytes and text ------------------------------------------------------- */

static char *convert(const void *p, gsize n, const char *to, const char *from,
                     gsize *len)
{
    return g_convert(p, (gssize)n, to, from, NULL, len, NULL);
}

/* read_only is set for what cannot be written back the way it was. */
static char *to_text(GBytes *data, Encoding *enc, bool *crlf, bool *read_only)
{
    gsize n, len = 0;
    const char *p = g_bytes_get_data(data, &n);
    char *s = NULL;
    *read_only = false;
    if (n >= 3 && !memcmp(p, "\xef\xbb\xbf", 3) && g_utf8_validate(p + 3, (gssize)n - 3, NULL)) {
        *enc = ENC_UTF8_BOM;
        s = g_strndup(p + 3, n - 3);
    } else if (n >= 2 && !(n & 1) && !memcmp(p, "\xff\xfe", 2)) {
        *enc = ENC_UTF16LE;
        s = convert(p + 2, n - 2, "UTF-8", "UTF-16LE", &len);
    } else if (n >= 2 && !(n & 1) && !memcmp(p, "\xfe\xff", 2)) {
        *enc = ENC_UTF16BE;
        s = convert(p + 2, n - 2, "UTF-8", "UTF-16BE", &len);
    } else if (!n || g_utf8_validate(p, (gssize)n, NULL)) {
        *enc = ENC_UTF8;
        s = n ? g_strndup(p, n) : g_strdup("");
    }
    if (s && len && strlen(s) != len)
        g_clear_pointer(&s, g_free);        /* zero characters */
    if (!s) {
        g_autofree char *copy = g_memdup2(p, n);
        bool windows = false;
        for (gsize i = 0; i < n; i++) {
            windows = windows || ((guchar)copy[i] >= 0x80 && (guchar)copy[i] < 0xa0);
            if (!copy[i]) {
                copy[i] = ' ';
                *read_only = true;
            }
        }
        /* These are control characters in Latin 1, but quotes and dashes in Windows. */
        *enc = ENC_CP1252;
        if (windows && !*read_only)
            s = convert(copy, n, "UTF-8", "WINDOWS-1252", &len);
        if (!s) {
            /* Every byte is something in Latin 1, so nothing gets lost. */
            *enc = ENC_LATIN1;
            s = convert(copy, n, "UTF-8", "ISO-8859-1", &len);
        }
    }
    /* With only Windows line ends, they are put back when saving. */
    gsize pairs = 0, lone = 0;
    for (const char *c = s; *c; c++) {
        if (*c == '\r' && c[1] == '\n') {
            pairs++;
            c++;
        } else if (*c == '\r' || *c == '\n') {
            lone++;
        }
    }
    *crlf = pairs && !lone;
    if (*crlf) {
        char *w = s;
        for (const char *c = s; *c; c++)
            if (*c != '\r')
                *w++ = *c;
        *w = 0;
    }
    return s;
}

static bool too_long(const char *line, const char *end)
{
    if (end - line > MAX_LINE)
        return true;
    for (const char *word = line; end - line > MAX_WORD; line++) {
        if (line - word > MAX_WORD)
            return true;
        if (!g_ascii_isalnum(*line) && !strchr("+/=_%.", *line))
            word = line + 1;
    }
    return false;
}

/* Breaks up lines that are too long to be shown. NULL if there are none. */
static char *cut_long_lines(const char *text)
{
    GString *s = NULL;
    for (const char *line = text, *end; *line; line = *end ? end + 1 : end) {
        if (!(end = strchr(line, '\n')))
            end = line + strlen(line);
        if (!s && too_long(line, end))
            s = g_string_new_len(text, line - text);
        if (!s)
            continue;
        while (end - line > PIECE) {
            const char *stop = g_utf8_find_prev_char(line, line + PIECE);
            for (const char *c = stop; c > stop - PIECE / 4; c--)
                if (*c == ' ' || *c == ',') {
                    stop = c + 1;
                    break;
                }
            g_string_append_len(s, line, stop - line);
            g_string_append_c(s, '\n');
            line = stop;
        }
        g_string_append_len(s, line, end - line + (*end != 0));
    }
    return s ? g_string_free(s, FALSE) : NULL;
}

/* Changes enc if the text has characters the old one lacks. */
static GBytes *to_bytes(const char *text, Encoding *enc, bool crlf)
{
    g_autoptr(GString) s = g_string_new(NULL);
    gsize len;
    if (crlf) {
        for (const char *c = text; *c; c++) {
            if (*c == '\n')
                g_string_append_c(s, '\r');
            g_string_append_c(s, *c);
        }
    } else {
        g_string_assign(s, text);
    }
    if (*enc == ENC_LATIN1 || *enc == ENC_CP1252) {
        char *out = convert(s->str, s->len,
                            *enc == ENC_LATIN1 ? "ISO-8859-1" : "WINDOWS-1252", "UTF-8",
                            &len);
        if (out)
            return g_bytes_new_take(out, len);
        *enc = ENC_UTF8;
    }
    if (*enc == ENC_UTF16LE || *enc == ENC_UTF16BE) {
        bool le = *enc == ENC_UTF16LE;
        g_autofree char *out =
            convert(s->str, s->len, le ? "UTF-16LE" : "UTF-16BE", "UTF-8", &len);
        GByteArray *a = g_byte_array_new();
        g_byte_array_append(a, (const guint8 *)(le ? "\xff\xfe" : "\xfe\xff"), 2);
        g_byte_array_append(a, (const guint8 *)out, (guint)len);
        return g_byte_array_free_to_bytes(a);
    }
    if (*enc == ENC_UTF8_BOM)
        g_string_prepend(s, "\xef\xbb\xbf");
    return g_bytes_new(s->str, s->len);
}

/* ---- loading and saving -------------------------------------------------------------- */

typedef struct {
    struct TextPrivate *t;          /* a reference */
    Vault      *vault;
    char       *path;
    GBytes     *data;
    struct stat st, expected;
    bool        force, changed;
    int         result;
    TextLoaded  loaded;             /* one of these two */
    TextSaved   saved;
    gpointer    func_data;
} Job;

static void private_unref(struct TextPrivate *t)
{
    if (!--t->refs)
        g_free(t);
}

static Job *job_new(TextFile *f, gpointer data)
{
    Job *j = g_new0(Job, 1);
    j->t = f->priv;
    j->t->refs++;
    j->vault = vault_ref(f->vault);
    j->path = g_strdup(f->path);
    j->func_data = data;
    return j;
}

static void job_free(Job *j)
{
    private_unref(j->t);
    vault_unref(j->vault);
    g_clear_pointer(&j->data, g_bytes_unref);
    g_free(j->path);
    g_free(j);
}

static void load_run(gpointer data)
{
    Job *j = data;
    j->result = vault_stat(j->vault, j->path, &j->st);
    if (!j->result)
        j->result = vault_load(j->vault, j->path, MAX_TEXT, &j->data);
}

static void load_done(gpointer data)
{
    Job *j = data;
    TextFile *f = j->t->file;
    if (f && j->result) {
        j->loaded(NULL, j->result == -EFBIG ? "It is too large for the text editor."
                                            : error_advice(j->result), j->func_data);
    } else if (f) {
        bool binary;
        g_autofree char *text = to_text(j->data, &j->t->encoding, &f->crlf, &binary);
        g_autofree char *pieces = cut_long_lines(text);
        f->encoding = encoding_names[j->t->encoding];
        f->cut_up = pieces != NULL;
        f->read_only = binary || f->cut_up || vault_read_only(f->vault);
        j->t->st = j->st;
        j->loaded(pieces ? pieces : text, NULL, j->func_data);
    }
    job_free(j);
}

void text_file_load(TextFile *f, TextLoaded func, gpointer data)
{
    Job *j = job_new(f, data);
    j->loaded = func;
    run_async(load_run, load_done, j);
}

static void save_run(gpointer data)
{
    Job *j = data;
    gsize n;
    const void *p = g_bytes_get_data(j->data, &n);
    if (!j->force && !vault_stat(j->vault, j->path, &j->st))
        j->changed = j->st.st_size != j->expected.st_size ||
                     j->st.st_mtim.tv_sec != j->expected.st_mtim.tv_sec ||
                     j->st.st_mtim.tv_nsec != j->expected.st_mtim.tv_nsec;
    if (!j->changed)
        j->result = vault_store(j->vault, j->path, p, n);
    if (!j->changed && !j->result)
        j->result = vault_stat(j->vault, j->path, &j->st);
}

static void save_done(gpointer data)
{
    Job *j = data;
    if (!j->changed && !j->result)
        j->t->st = j->st;
    if (j->t->file)
        j->saved(j->changed, j->result ? error_text(j->result) : NULL, j->func_data);
    job_free(j);
}

void text_file_save(TextFile *f, const char *text, bool force, TextSaved func, gpointer data)
{
    Encoding before = f->priv->encoding;
    Job *j = job_new(f, data);
    j->data = to_bytes(text, &f->priv->encoding, f->crlf);
    if (before != f->priv->encoding)
        toast("The file is now UTF-8, as %s lacks some of its characters",
              encoding_names[before]);
    f->encoding = encoding_names[f->priv->encoding];
    j->saved = func;
    j->force = force;
    j->expected = f->priv->st;
    run_async(save_run, save_done, j);
}

char *text_file_rescue(TextFile *f, const char *text)
{
    Encoding enc = f->priv->encoding;
    g_autoptr(GBytes) data = to_bytes(text, &enc, f->crlf);
    g_autofree char *dir = vault_path_parent(f->path);
    const char *name = vault_path_name(f->path);
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name)
        dot = name + strlen(name);
    g_autofree char *copy = g_strdup_printf("%.*s (recovered)%s", (int)(dot - name), name, dot);
    g_autofree char *path = vault_path_join(dir, copy);
    struct stat st;
    for (int i = 2; !vault_stat(f->vault, path, &st) && i < 1000; i++) {
        g_autofree char *other = op_numbered_name(copy, false, i);
        g_free(path);
        path = vault_path_join(dir, other);
    }
    gsize n;
    const void *p = g_bytes_get_data(data, &n);
    return vault_store(f->vault, path, p, n) ? NULL : display_name(vault_path_name(path));
}

TextFile *text_file_new(Vault *v, const char *path)
{
    TextFile *f = g_new0(TextFile, 1);
    f->vault = vault_ref(v);
    f->path = g_strdup(path);
    f->encoding = encoding_names[ENC_UTF8];
    f->priv = g_new0(struct TextPrivate, 1);
    f->priv->refs = 1;
    f->priv->file = f;
    return f;
}

void text_file_free(TextFile *f)
{
    f->priv->file = NULL;
    private_unref(f->priv);
    vault_unref(f->vault);
    g_free(f->path);
    g_free(f);
}
