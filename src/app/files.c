/* TuxFS - one file or folder as an explorer lists it.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <string.h>

#include "files.h"
#include "front.h"
#include "play.h"

#define THUMB_SIZE      192     /* pixels */
#define THUMBS_KEPT     500     /* that no cell shows any more */
#define THUMB_THREADS   3

G_DEFINE_FINAL_TYPE(TfFile, tf_file, G_TYPE_OBJECT)

static guint sig_changed;

static void drop_thumb(TfFile *f)
{
    if (f->thumb)
        front_thumbnail_free(g_steal_pointer(&f->thumb));
}

static void tf_file_finalize(GObject *o)
{
    TfFile *f = TF_FILE(o);
    g_free(f->path);
    g_free(f->name);
    g_free(f->shown);
    g_free(f->place);
    g_free(f->sort_name);
    drop_thumb(f);
    G_OBJECT_CLASS(tf_file_parent_class)->finalize(o);
}

static void tf_file_class_init(TfFileClass *c)
{
    G_OBJECT_CLASS(c)->finalize = tf_file_finalize;
    sig_changed = g_signal_new("changed", TF_TYPE_FILE, G_SIGNAL_RUN_LAST, 0,
                               NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void tf_file_init(TfFile *f)
{
}

void tf_file_changed(TfFile *f)
{
    g_signal_emit(f, sig_changed, 0);
}

/* ---- kinds -------------------------------------------------------------------- */

/* DroidFS's lists, with what else the desktop can show. */
static const char *const extensions[] = {
    [FILE_IMAGE] = " png jpg jpeg jpe jfif gif avif webp bmp heic heif tif tiff "
                   "svg ico jxl ",
    [FILE_VIDEO] = " mp4 webm mkv mov m4v avi mpg mpeg ogv wmv flv 3gp mts m2ts ",
    [FILE_AUDIO] = " mp3 ogg oga m4a wav flac opus aac wma aif aiff ",
    [FILE_TEXT] = " asc asm awk bash c cc cfg cmake conf cpp css csv desktop diff "
                  "dot g4 go gradle h hh hpp hs htm html ini java js json jsx kt "
                  "lisp log lua markdown md mod nfo org patch php pl pro "
                  "properties py qml rb rc rs rst sh smali sql srt ssa ass tex "
                  "toml ts tsx txt vala vim vtt xml yaml yml ",
    [FILE_PDF] = " pdf ",
    [FILE_ARCHIVE] = " zip tar gz tgz bz2 xz zst 7z rar iso deb rpm jar apk ",
    [FILE_LINK] = NULL,
};

FileKind file_kind(const char *name, mode_t mode)
{
    if (S_ISDIR(mode))
        return FILE_FOLDER;
    if (S_ISLNK(mode))
        return FILE_LINK;
    if (!S_ISREG(mode))
        return FILE_OTHER;
    const char *dot = strrchr(name, '.');
    if (dot && dot != name && dot[1] && !strchr(dot, ' ')) {
        g_autofree char *lower = g_ascii_strdown(dot + 1, -1);
        g_autofree char *word = g_strconcat(" ", lower, " ", NULL);
        for (guint k = 0; k < G_N_ELEMENTS(extensions); k++)
            if (extensions[k] && strstr(extensions[k], word))
                return k;
    }
    /* What the desktop's own list of file types has to say. */
    gboolean unsure = TRUE;
    g_autofree char *type = g_content_type_guess(name, NULL, 0, &unsure);
    g_autofree char *mime = type ? g_content_type_get_mime_type(type) : NULL;
    if (unsure || !mime)
        return FILE_OTHER;
    return g_str_has_prefix(mime, "text/")    ? FILE_TEXT
           : g_str_has_prefix(mime, "image/") ? FILE_IMAGE
           : g_str_has_prefix(mime, "video/") ? FILE_VIDEO
           : g_str_has_prefix(mime, "audio/") ? FILE_AUDIO : FILE_OTHER;
}

/* An MPEG transport stream from TV, or TypeScript. */
static bool may_be_recording(const char *name)
{
    gsize n = strlen(name);
    return n > 3 && !g_ascii_strcasecmp(name + n - 3, ".ts");
}

TfFile *tf_file_new(const char *dir, const VaultEntry *e, const char *place)
{
    TfFile *f = g_object_new(TF_TYPE_FILE, NULL);
    f->path = vault_path_join(dir, e->name);
    f->name = g_strdup(e->name);
    f->shown = display_name(e->name);
    f->place = g_strdup(place);
    g_autofree char *folded = g_utf8_casefold(f->shown, -1);
    f->sort_name = g_utf8_collate_key_for_filename(folded, -1);
    f->kind = file_kind(e->name, e->st.st_mode);
    f->mode = e->st.st_mode;
    f->mtime = e->st.st_mtim.tv_sec * G_GINT64_CONSTANT(1000000000) +
               e->st.st_mtim.tv_nsec;
    f->size_known = S_ISREG(e->st.st_mode);
    f->size = f->size_known ? (guint64)e->st.st_size : 0;
    f->items = -1;
    /* Nobody writes half a megabyte of TypeScript. look_inside() is more exact. */
    if (f->kind == FILE_TEXT && f->size > 512 << 10 && may_be_recording(f->name))
        f->kind = FILE_VIDEO;
    return f;
}

char *tf_file_details(const TfFile *f, bool place)
{
    g_autofree char *size = NULL;
    char n[32];
    if (!settings.details)
        ;
    else if (S_ISREG(f->mode))
        size = format_size(f->size);
    else if (f->kind == FILE_FOLDER && f->items >= 0)
        size = g_strdup(f->items ? format_items((guint)f->items, n) : "Empty");
    const char *where = place && f->place && *f->place ? f->place : NULL;
    if (where && size)
        return g_strdup_printf("%s · %s", where, size);
    return where ? g_strdup(where) : size ? g_steal_pointer(&size) : g_strdup("");
}

bool tf_file_update(TfFile *f, const TfFile *newer)
{
    bool same = f->mtime == newer->mtime && f->mode == newer->mode &&
                (!newer->size_known || f->size == newer->size);
    if (same)
        return false;
    f->mtime = newer->mtime;
    f->mode = newer->mode;
    if (newer->size_known) {        /* not a folder */
        f->size = newer->size;
        drop_thumb(f);
        f->thumb_state = THUMB_NONE;
    }
    tf_file_changed(f);
    return true;
}

/* ---- pictures ------------------------------------------------------------------- */

typedef struct {
    TfFile  *file;
    Vault   *vault;
    guint    serial;
    bool     skipped;
    gpointer thumb;
} ThumbJob;

static GThreadPool *pool;
static GQueue kept = G_QUEUE_INIT;  /* files with a picture, oldest first */

static gboolean thumb_done(gpointer data)
{
    ThumbJob *j = data;
    TfFile *f = j->file;
    if (j->thumb && vault_is_locked(j->vault))
        front_thumbnail_free(g_steal_pointer(&j->thumb));
    f->thumb_state = j->skipped ? THUMB_NONE : j->thumb ? THUMB_READY : THUMB_FAILED;
    if (j->thumb) {
        drop_thumb(f);
        f->thumb = j->thumb;
        g_queue_push_tail(&kept, g_object_ref(f));
    }
    /* Shown again in the meantime? */
    if (j->skipped)
        tf_file_want_thumb(f, j->vault);
    for (guint n = g_queue_get_length(&kept); n > THUMBS_KEPT; n--) {
        TfFile *old = g_queue_pop_head(&kept);
        if (old->shown_by > 0) {
            g_queue_push_tail(&kept, old);
            continue;
        }
        drop_thumb(old);
        old->thumb_state = THUMB_NONE;
        g_object_unref(old);
    }
    if (j->thumb)
        tf_file_changed(f);
    g_object_unref(f);
    vault_unref(j->vault);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static void thumb_work(gpointer data, gpointer unused)
{
    ThumbJob *j = data;
    if (g_atomic_int_get(&j->file->shown_by) > 0 && !vault_is_locked(j->vault))
        j->thumb = front_thumbnail(j->vault, j->file->path, j->file->kind, THUMB_SIZE);
    else
        j->skipped = true;
    g_idle_add(thumb_done, j);
}

static gint newest_first(gconstpointer a, gconstpointer b, gpointer unused)
{
    const ThumbJob *x = a, *y = b;
    return x->serial < y->serial ? 1 : x->serial > y->serial ? -1 : 0;
}

void tf_file_want_thumb(TfFile *f, Vault *vault)
{
    static guint serial;
    if (f->shown_by <= 0 || f->thumb_state != THUMB_NONE || !settings.thumbnails || !f->size ||
        (f->kind != FILE_IMAGE && f->kind != FILE_VIDEO))
        return;
    if (!pool) {
        pool = g_thread_pool_new(thumb_work, NULL, THUMB_THREADS, FALSE, NULL);
        g_thread_pool_set_sort_function(pool, newest_first, NULL);
    }
    ThumbJob *j = g_new0(ThumbJob, 1);
    j->file = g_object_ref(f);
    j->vault = vault_ref(vault);
    j->serial = ++serial;
    f->owner = vault;
    f->thumb_state = THUMB_WANTED;
    g_thread_pool_push(pool, j, NULL);
}

void tf_file_show(TfFile *f, Vault *vault)
{
    g_atomic_int_inc(&f->shown_by);
    tf_file_want_thumb(f, vault);
}

void tf_file_hide(TfFile *f)
{
    g_atomic_int_add(&f->shown_by, -1);
}

void tf_files_forget(const Vault *vault)
{
    for (guint n = g_queue_get_length(&kept); n; n--) {
        TfFile *f = g_queue_pop_head(&kept);
        if (f->owner != vault) {
            g_queue_push_tail(&kept, f);
            continue;
        }
        drop_thumb(f);
        f->thumb_state = THUMB_FAILED;
        g_object_unref(f);
    }
}

/* ---- sorting ---------------------------------------------------------------------- */

int tf_file_by_folder(const TfFile *a, const TfFile *b)
{
    return settings.folders_first
               ? (b->kind == FILE_FOLDER) - (a->kind == FILE_FOLDER) : 0;
}

int tf_file_compare(const TfFile *a, const TfFile *b, SortKey by)
{
    if (by == SORT_SIZE && a->size != b->size)
        return a->size < b->size ? -1 : 1;
    if (by == SORT_DATE && a->mtime != b->mtime)
        return a->mtime < b->mtime ? -1 : 1;
    int c = strcmp(a->sort_name, b->sort_name);
    return c ? c : strcmp(a->path, b->path);
}

/* ---- opening ----------------------------------------------------------------------- */

static FileKind look_inside(Vault *v, const char *path)
{
    guchar head[4096];
    VaultFile *file;
    if (vault_file_open(v, path, O_RDONLY, 0, &file))
        return FILE_OTHER;
    ssize_t n = vault_file_read(file, head, sizeof head, 0);
    vault_file_close(file);
    if (n < 0)
        return FILE_OTHER;
    if (n == 0)
        return FILE_TEXT;
    if (n > 4 && !memcmp(head, "%PDF", 4))
        return FILE_PDF;
    if (n > 376 && head[0] == 'G' && head[188] == 'G' && head[376] == 'G')
        return FILE_VIDEO;          /* an MPEG transport stream */
    gboolean unsure;
    g_autofree char *type = g_content_type_guess(NULL, head, (gsize)n, &unsure);
    g_autofree char *mime = type ? g_content_type_get_mime_type(type) : NULL;
    if (mime && !unsure) {
        if (g_str_has_prefix(mime, "image/"))
            return FILE_IMAGE;
        if (g_str_has_prefix(mime, "video/"))
            return FILE_VIDEO;
        if (g_str_has_prefix(mime, "audio/"))
            return FILE_AUDIO;
    }
    /* Text has no zero bytes, and only the end may be cut within a character. */
    const char *end;
    if (memchr(head, 0, (size_t)n))
        return FILE_OTHER;
    if (g_utf8_validate((char *)head, n, &end) || (char *)head + n - end < 4)
        return FILE_TEXT;
    return FILE_OTHER;
}

FileKind tf_file_open_as(TfFile *f, Vault *v, FileKind as, const char **why)
{
    if (S_ISREG(f->mode) && as == FILE_OTHER)
        as = look_inside(v, f->path);
    else if (S_ISREG(f->mode) && as == f->kind && may_be_recording(f->name))
        as = look_inside(v, f->path) == FILE_VIDEO ? FILE_VIDEO : FILE_TEXT;
    *why = as == FILE_VIDEO || as == FILE_AUDIO ? player_unavailable()
           : as == FILE_PDF ? pdf_unavailable()
           : as == FILE_ARCHIVE || as == FILE_OTHER
               ? "TuxFS has no viewer for this kind of file." : NULL;
    return *why ? FILE_OTHER : as;
}

TfFile *tf_file_follow(TfFile *link, Vault *v)
{
    g_autofree char *path = g_strdup(link->path);
    struct stat st = {.st_mode = S_IFLNK};
    for (int i = 0; S_ISLNK(st.st_mode); i++) {
        g_autofree char *target = NULL, *dir = vault_path_parent(path);
        int r = i < 40 ? vault_readlink(v, path, &target) : -ELOOP;
        if (r) {
            toast("“%s” cannot be opened: %s", link->shown, error_text(r));
            return NULL;
        }
        g_autofree char *joined = *target == '/' ? NULL : vault_path_join(dir, target);
        g_free(path);
        path = joined ? g_canonicalize_filename(joined, "/") : NULL;
        if (!path || vault_stat(v, path, &st)) {
            g_autofree char *shown = display_name(target);
            toast("The link leads to “%s”, which is not in the vault", shown);
            return NULL;
        }
    }
    g_autofree char *dir = vault_path_parent(path);
    VaultEntry e = {(char *)vault_path_name(path), st};
    TfFile *to = tf_file_new(dir, &e, NULL);
    g_free(to->path);               /* it may be the folder at the top */
    to->path = g_steal_pointer(&path);
    return to;
}
