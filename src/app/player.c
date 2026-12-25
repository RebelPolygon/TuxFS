/* TuxFS - playing films and music, if GStreamer is installed.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * GStreamer asks for one part of the file after another and gets it decrypted in
 * memory; nothing is written anywhere. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#include "gst.h"
#include "play.h"

#define CHUNK           (512 << 10)

struct Gst gst;

/* ======================================================================== */
/* Loading GStreamer                                                         */
/* ======================================================================== */

/* A file called "film.mp4" can be nothing but a list of addresses. Asking for them would
 * tell somebody that this vault is open here, and even its preview would do that. So all
 * parts of GStreamer that get something from elsewhere are taken out, in this program. */
static void stay_offline(void)
{
    gpointer registry = gst.registry_get();
    GList *all = gst.registry_get_feature_list(registry, gst.element_factory_get_type());
    for (GList *l = all; l; l = l->next) {
        const char *what = gst.element_factory_get_metadata(l->data, "klass");
        g_autofree char *name = gst.object_get_name(l->data);
        bool source = gst.element_factory_get_uri_type(l->data) == GST_URI_SRC &&
                      strcmp(name, "appsrc");
        if (source || (what && (strstr(what, "Network") || strstr(what, "Adaptive"))))
            gst.registry_remove_feature(registry, l->data);
    }
    g_list_free_full(all, gst.object_unref);
}

static gpointer load_gst(gpointer unused)
{
    static const struct {
        const char *name;
        gpointer   *to;
    } symbols[] = {
#define X(ret, name, args) {"gst_" #name, (gpointer *)&gst.name},
        GST_FUNCTIONS(X)
#undef X
    };
    static const char *const elements[] = {"playbin", "appsrc", "appsink",
                                           "videoconvert", "autoaudiosink"};
#define NEEDED "Playing videos and music needs GStreamer. Its packages are called "
    const char *missing = by_system(
        NEEDED "gstreamer1.0-plugins-base, gstreamer1.0-plugins-good and gstreamer1.0-libav.",
        NEEDED "gstreamer1-plugins-base, gstreamer1-plugins-good and gstreamer1-plugin-libav.",
        NEEDED "gst-plugins-base, gst-plugins-good and gst-libav.",
        "Playing videos and music needs GStreamer, with its “base”, “good” and “libav” plugins.");
#undef NEEDED
#define HALF "GStreamer is installed, but without its “base” and “good” plugins."
    const char *incomplete = by_system(
        HALF " The packages are called gstreamer1.0-plugins-base and gstreamer1.0-plugins-good.",
        HALF " The packages are called gstreamer1-plugins-base and gstreamer1-plugins-good.",
        HALF " The packages are called gst-plugins-base and gst-plugins-good.", HALF);
#undef HALF
    void *lib = dlopen("libgstreamer-1.0.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!lib)
        return (gpointer)missing;
    for (guint i = 0; i < G_N_ELEMENTS(symbols); i++)
        if (!(*symbols[i].to = dlsym(lib, symbols[i].name)))
            return (gpointer)missing;
    if (!gst.init_check(NULL, NULL, NULL))
        return (gpointer)missing;
    for (guint i = 0; i < G_N_ELEMENTS(elements); i++) {
        gpointer f = gst.element_factory_find(elements[i]);
        if (!f)
            return (gpointer)incomplete;
        gst.object_unref(f);
    }
    stay_offline();
    return NULL;
}

const char *player_unavailable(void)
{
    static GOnce once = G_ONCE_INIT;
    return g_once(&once, load_gst, NULL);
}

/* ======================================================================== */
/* Handing out the file                                                      */
/* ======================================================================== */

typedef struct {
    gint       refs;
    VaultFile *file;
    guint64    size, at;            /* only used by the source's thread */
    int        damaged;             /* parts in a row that could not be read */
} Feed;

#define DAMAGED_MAX     64          /* then the rest is given up, too */

static Feed *feed_new(Vault *v, const char *path, int *error)
{
    struct stat st;
    Feed *f = g_new0(Feed, 1);
    f->refs = 1;
    int r = vault_file_open(v, path, O_RDONLY, 0, &f->file);
    if (!r && (r = vault_file_stat(f->file, &st)))
        vault_file_close(f->file);
    if (r) {
        g_free(f);
        *error = r;
        return NULL;
    }
    f->size = (guint64)st.st_size;
    return f;
}

static void feed_unref(gpointer data, GClosure *closure)
{
    Feed *f = data;
    if (!g_atomic_int_dec_and_test(&f->refs))
        return;
    vault_file_close(f->file);
    g_free(f);
}

/* A damaged part is replaced by zeros. That costs a film a moment of its picture;
 * ending here would cost all that follows. */
static ssize_t feed_read(Feed *f, guint8 *to, gsize n)
{
    ssize_t r = vault_file_read(f->file, to, n, (off_t)f->at);
    if (r != -EIO) {
        f->damaged = 0;
        return r;
    }
    gsize done = 0;
    while (done < n && f->damaged < DAMAGED_MAX) {
        gsize part = MIN(n - done, 4096 - (gsize)((f->at + done) % 4096));
        r = vault_file_read(f->file, to + done, part, (off_t)(f->at + done));
        if (r == -EIO) {
            memset(to + done, 0, part);
            r = (ssize_t)part;
            f->damaged++;
        } else if (r > 0) {
            f->damaged = 0;
        } else {
            break;
        }
        done += (gsize)r;
    }
    return (ssize_t)done;
}

static void feed_data(GstElement *src, guint wanted, gpointer data)
{
    Feed *f = data;
    GstMapInfo map;
    int flow;
    gsize n = f->at >= f->size ? 0
              : (gsize)MIN(f->size - f->at,
                           wanted && wanted != G_MAXUINT ? wanted : CHUNK);
    GstBuffer *b = n ? gst.buffer_new_allocate(NULL, n, NULL) : NULL;
    if (b && gst.buffer_map(b, &map, GST_MAP_WRITE)) {
        ssize_t r = feed_read(f, map.data, n);
        gst.buffer_unmap(b, &map);
        if (r > 0) {
            if ((gsize)r < n)
                gst.buffer_set_size(b, r);
            b->offset = f->at;
            b->offset_end = f->at + (guint64)r;
            f->at += (guint64)r;
            g_signal_emit_by_name(src, "push-buffer", b, &flow);
            gst.mini_object_unref(b);
            return;
        }
    }
    if (b)
        gst.mini_object_unref(b);
    g_signal_emit_by_name(src, "end-of-stream", &flow);
}

static gboolean feed_seek(GstElement *src, guint64 offset, gpointer data)
{
    ((Feed *)data)->at = offset;
    return TRUE;
}

static void source_setup(GstElement *playbin, GstElement *src, gpointer data)
{
    Feed *f = data;
    f->at = 0;
    g_object_set(src, "stream-type", 2 /* random access */, "format",
                 GST_FORMAT_BYTES, "size", (gint64)f->size, "max-bytes",
                 (guint64)(4 * CHUNK), NULL);
    g_atomic_int_inc(&f->refs);
    g_signal_connect_data(src, "need-data", G_CALLBACK(feed_data), f, feed_unref, 0);
    g_atomic_int_inc(&f->refs);
    g_signal_connect_data(src, "seek-data", G_CALLBACK(feed_seek), f, feed_unref, 0);
}

/* A pipeline for one file, with pictures of this format going to *sink. */
static GstElement *pipe_new(Vault *v, const char *path, const char *format,
                            GstElement **sink, int *error)
{
    Feed *f = feed_new(v, path, error);
    if (!f)
        return NULL;
    GstElement *p = gst.element_factory_make("playbin", NULL);
    *sink = gst.element_factory_make("appsink", NULL);
    g_autofree char *caps_text = g_strdup_printf(
        "video/x-raw, format=(string)%s, pixel-aspect-ratio=(fraction)1/1", format);
    GstCaps *caps = gst.caps_from_string(caps_text);
    g_object_set(*sink, "caps", caps, "max-buffers", 2, "drop", TRUE, NULL);
    gst.mini_object_unref(caps);
    g_object_set(p, "video-sink", *sink, "uri", "appsrc://", NULL);
    /* Films made by phones are often stored turned. */
    GstElement *flip = gst.element_factory_make("videoflip", NULL);
    if (flip) {
        g_object_set(flip, "video-direction", 8 /* as the file says */, NULL);
        g_object_set(p, "video-filter", flip, NULL);
    }
    g_signal_connect_data(p, "source-setup", G_CALLBACK(source_setup), f,
                          feed_unref, 0);
    return p;
}

/* The picture in a sample as tightly packed 32-bit pixels. */
static GBytes *sample_pixels(GstSample *s, int *w, int *h)
{
    GstCaps *caps = gst.sample_get_caps(s);
    GstBuffer *b = gst.sample_get_buffer(s);
    GstMapInfo map;
    GBytes *bytes = NULL;
    const GstStructure *st = caps ? gst.caps_get_structure(caps, 0) : NULL;
    if (!b || !st || !gst.structure_get_int(st, "width", w) ||
        !gst.structure_get_int(st, "height", h) || *w <= 0 || *h <= 0 ||
        !gst.buffer_map(b, &map, GST_MAP_READ))
        return NULL;
    gsize need = (gsize)*w * 4 * (gsize)*h;
    if (map.size >= need)
        bytes = g_bytes_new(map.data, need);
    gst.buffer_unmap(b, &map);
    return bytes;
}

static GBytes *special_still(Vault *vault, const char *path, int *w, int *h)
{
    guint8 start[PICTURE_START];
    VaultFile *f;
    g_autoptr(GBytes) data = NULL;
    if (vault_file_open(vault, path, O_RDONLY, 0, &f))
        return NULL;
    ssize_t n = vault_file_read(f, start, sizeof start, 0);
    vault_file_close(f);
    return n == sizeof start && picture_is_special(start, sizeof start) &&
           !vault_load(vault, path, 128 << 20, &data) ? picture_decode_special(data, w, h)
                                                      : NULL;
}

GBytes *player_still(Vault *vault, const char *path, int *w, int *h)
{
    GstElement *sink;
    GstSample *sample = NULL;
    gint64 length = 0;
    int error;
    GBytes *picture = special_still(vault, path, w, h);
    if (picture || player_unavailable())
        return picture;
    GstElement *p = pipe_new(vault, path, "RGBA", &sink, &error);
    if (!p)
        return NULL;
    GstElement *silence = gst.element_factory_make("fakesink", NULL);
    g_object_set(p, "audio-sink", silence, "flags", GST_PLAY_FLAG_VIDEO, NULL);
    const guint64 patience = 6 * GST_SECOND;
    if (gst.element_set_state(p, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE &&
        gst.element_get_state(p, NULL, NULL, patience) == GST_STATE_CHANGE_SUCCESS) {
        /* Films tend to start with a black picture. */
        if (gst.element_query_duration(p, GST_FORMAT_TIME, &length) &&
            length > 2 * GST_SECOND &&
            gst.element_seek(p, 1, GST_FORMAT_TIME,
                             GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
                             GST_SEEK_TYPE_SET, MIN(length / 10, 20 * GST_SECOND),
                             GST_SEEK_TYPE_NONE, -1))
            gst.element_get_state(p, NULL, NULL, patience);
        g_signal_emit_by_name(sink, "try-pull-preroll", (guint64)GST_SECOND, &sample);
    }
    GBytes *pixels = sample ? sample_pixels(sample, w, h) : NULL;
    if (sample)
        gst.mini_object_unref(sample);
    gst.element_set_state(p, GST_STATE_NULL);
    gst.object_unref(p);
    return pixels;
}

/* ======================================================================== */
/* Subtitles from separate files                                             */
/* ======================================================================== */

typedef struct {
    gint64 from, to;                /* ns */
    char  *text;
} Cue;

static void cue_free(gpointer data)
{
    g_free(((Cue *)data)->text);
    g_free(data);
}

/* "1:02:03,456", "02:03.456" or "1:02:03.45" */
static bool parse_stamp(const char **p, gint64 *ns)
{
    gint64 total = 0, field = 0;
    const char *c = *p;
    int digits = 0;
    while (*c == ' ' || *c == '\t')
        c++;
    for (; g_ascii_isdigit(*c) || *c == ':'; c++) {
        if (*c == ':') {
            total = (total + field) * 60;
            field = 0;
        } else {
            field = field * 10 + (*c - '0');
            digits++;
        }
    }
    total = (total + field) * GST_SECOND;
    if (*c == ',' || *c == '.')
        for (gint64 unit = GST_SECOND / 10; g_ascii_isdigit(*++c); unit /= 10)
            total += (*c - '0') * unit;
    *p = c;
    *ns = total;
    return digits > 0;
}

/* Removes <i>, {\an8} and the like, and decodes the few entities in use. */
static char *plain_cue(const char *s)
{
    GString *out = g_string_new(NULL);
    static const char *const entities[][2] = {
        {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&nbsp;", "\u00a0"},
        {"&lrm;", ""}, {"&rlm;", ""}};
    while (*s) {
        const char *end = *s == '<' ? strchr(s, '>')
                          : *s == '{' && s[1] == '\\' ? strchr(s, '}') : NULL;
        bool found = false;
        if (end) {
            s = end + 1;
            continue;
        }
        if (*s == '\\' && (s[1] == 'N' || s[1] == 'n')) {
            g_string_append_c(out, '\n');
            s += 2;
            continue;
        }
        for (guint i = 0; *s == '&' && !found && i < G_N_ELEMENTS(entities); i++)
            if (g_str_has_prefix(s, entities[i][0])) {
                g_string_append(out, entities[i][1]);
                s += strlen(entities[i][0]);
                found = true;
            }
        if (!found)
            g_string_append_c(out, *s++);
    }
    g_strstrip(out->str);
    return g_string_free(out, FALSE);
}

static int by_start(gconstpointer a, gconstpointer b)
{
    const Cue *x = *(Cue *const *)a, *y = *(Cue *const *)b;
    return x->from < y->from ? -1 : x->from > y->from;
}

/* SubRip, WebVTT, and the text of SubStation files. */
static GPtrArray *parse_subtitles(GBytes *data)
{
    gsize n;
    const char *raw = g_bytes_get_data(data, &n);
    g_autofree char *text = NULL;
    GPtrArray *cues = g_ptr_array_new_with_free_func(cue_free);
    if (n > 3 && !memcmp(raw, "\xef\xbb\xbf", 3))
        raw += 3, n -= 3;
    if (n > 2 && (!memcmp(raw, "\xff\xfe", 2) || !memcmp(raw, "\xfe\xff", 2)))
        text = g_convert(raw, (gssize)n, "UTF-8", "UTF-16", NULL, NULL, NULL);
    else if (n && g_utf8_validate(raw, (gssize)n, NULL))
        text = g_strndup(raw, n);
    else if (n)
        text = g_convert(raw, (gssize)n, "UTF-8", "WINDOWS-1252", NULL, NULL, NULL);
    if (!text)
        return cues;
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        const char *p = lines[i];
        Cue c = {0};
        g_strchomp(lines[i]);
        if (g_str_has_prefix(p, "Dialogue:")) {
            /* Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect */
            g_auto(GStrv) f = g_strsplit(p + 9, ",", 10);
            if (g_strv_length(f) < 10)
                continue;
            const char *a = f[1], *b = f[2];
            if (parse_stamp(&a, &c.from) && parse_stamp(&b, &c.to))
                c.text = plain_cue(f[9]);
        } else if (strstr(p, "-->") && parse_stamp(&p, &c.from)) {
            p = strstr(p, "-->");
            if (!p || (p += 3, !parse_stamp(&p, &c.to)))
                continue;
            GString *s = g_string_new(NULL);
            while (lines[i + 1] && *g_strchomp(lines[i + 1]))
                g_string_append_printf(s, "%s%s", s->len ? "\n" : "", lines[++i]);
            c.text = plain_cue(s->str);
            g_string_free(s, TRUE);
        }
        if (c.text && *c.text && c.to > c.from)
            g_ptr_array_add(cues, g_memdup2(&c, sizeof c));
        else
            g_free(c.text);
    }
    g_ptr_array_sort(cues, by_start);
    return cues;
}

/* ======================================================================== */
/* The player                                                                */
/* ======================================================================== */

struct Player {
    int         refs;               /* the owner, and threads that end */
    bool        closed;
    Vault      *vault;
    GPtrArray  *list;               /* paths */
    bool        video;
    PlayerFuncs funcs;
    gpointer    data;
    PlayerState state;              /* its texts are these: */
    char       *problem, *words, *title, *artist, *album;

    GstElement *pipe, *sink, *text_sink;
    GstBus     *bus;
    bool        failed, told;
    bool        ready;              /* asking it for anything before can take long, as
                                     * when the sound server does not respond */
    double      speed;
    gint64      seek_to;            /* being dragged to, or -1 */
    guint       timer, seek_timer;
    int         audio_track, text_track;    /* text: -1 none, else embedded */
    GPtrArray  *subtitles;          /* paths of separate files */
    int         subtitle;           /* the one in use, or -1 */
    GPtrArray  *cues;
    char       *missing;            /* what GStreamer lacks for this file */

    /* The newest picture, on its way from GStreamer's thread. */
    GMutex      lock;
    GBytes     *frame;
    int         frame_w, frame_h;
    guint       frame_idle;
    GPtrArray  *new_cues;           /* likewise, subtitles inside the film */
    guint       cue_idle;
};

static void load(Player *p);

static void player_unref(gpointer data)
{
    Player *p = data;
    if (--p->refs)
        return;
    vault_unref(p->vault);
    g_ptr_array_unref(p->list);
    g_ptr_array_unref(p->subtitles);
    g_clear_pointer(&p->cues, g_ptr_array_unref);
    g_ptr_array_unref(p->new_cues);
    g_mutex_clear(&p->lock);
    g_free(p->problem);
    g_free(p->words);
    g_free(p->title);
    g_free(p->artist);
    g_free(p->album);
    g_free(p);
}

/* Whether it is a different one. */
static bool set_text(char **to, const char **shown, const char *text)
{
    if (!g_strcmp0(*to, text))
        return false;
    char *copy = g_strdup(text);    /* before the old one is freed: tick() compares places */
    g_free(*to);
    *shown = *to = copy;
    return true;
}

static void changed(Player *p)
{
    if (!p->closed)
        p->funcs.changed(p->data);
}

/* ---- pictures ------------------------------------------------------------------- */

static gboolean frame_show(gpointer data)
{
    Player *p = data;
    g_mutex_lock(&p->lock);
    g_autoptr(GBytes) pixels = g_steal_pointer(&p->frame);
    int w = p->frame_w, h = p->frame_h;
    p->frame_idle = 0;
    g_mutex_unlock(&p->lock);
    if (!pixels)
        return G_SOURCE_REMOVE;
    p->funcs.picture(pixels, w, h, p->data);
    if (p->state.waits) {
        p->state.waits = false;
        changed(p);
    }
    return G_SOURCE_REMOVE;
}

/* In a thread of GStreamer's. */
static int frame_arrived(Player *p, GstElement *sink, const char *pull)
{
    GstSample *s = NULL;
    int w, h;
    g_signal_emit_by_name(sink, pull, &s);
    if (!s)
        return GST_FLOW_OK;
    GBytes *pixels = sample_pixels(s, &w, &h);
    gst.mini_object_unref(s);
    if (!pixels)
        return GST_FLOW_OK;
    g_mutex_lock(&p->lock);
    if (sink != p->sink) {          /* there is another film by now */
        g_bytes_unref(pixels);
    } else {
        g_clear_pointer(&p->frame, g_bytes_unref);
        p->frame = pixels;
        p->frame_w = w;
        p->frame_h = h;
        if (!p->frame_idle)
            p->frame_idle = g_idle_add_full(G_PRIORITY_DEFAULT, frame_show, p, NULL);
    }
    g_mutex_unlock(&p->lock);
    return GST_FLOW_OK;
}

static int new_sample(GstElement *sink, gpointer data)
{
    return frame_arrived(data, sink, "pull-sample");
}

static int new_preroll(GstElement *sink, gpointer data)
{
    return frame_arrived(data, sink, "pull-preroll");
}

/* ---- subtitles inside the film --------------------------------------------------------- */

/* They arrive some time before they are due. After jumping back, again. */
static gboolean cues_arrived(gpointer data)
{
    Player *p = data;
    g_mutex_lock(&p->lock);
    g_autoptr(GPtrArray) news = p->new_cues;
    p->new_cues = g_ptr_array_new_with_free_func(cue_free);
    p->cue_idle = 0;
    g_mutex_unlock(&p->lock);
    if (p->text_track < 0)
        return G_SOURCE_REMOVE;
    if (!p->cues)
        p->cues = g_ptr_array_new_with_free_func(cue_free);
    for (guint i = 0; i < news->len; i++) {
        const Cue *c = news->pdata[i];
        bool known = false;
        for (guint k = 0; !known && k < p->cues->len; k++) {
            const Cue *o = p->cues->pdata[k];
            known = o->from == c->from && g_str_equal(o->text, c->text);
        }
        if (!known) {
            Cue *copy = g_memdup2(c, sizeof *c);
            copy->text = g_strdup(c->text);
            g_ptr_array_add(p->cues, copy);
        }
    }
    g_ptr_array_sort(p->cues, by_start);
    return G_SOURCE_REMOVE;
}

/* In a thread of GStreamer's. */
static int new_text(GstElement *sink, gpointer data)
{
    Player *p = data;
    GstSample *s = NULL;
    GstMapInfo map;
    g_signal_emit_by_name(sink, "pull-sample", &s);
    if (!s)
        return GST_FLOW_OK;
    GstBuffer *b = gst.sample_get_buffer(s);
    GstCaps *caps = gst.sample_get_caps(s);
    const GstStructure *st = caps ? gst.caps_get_structure(caps, 0) : NULL;
    const char *format = st ? gst.structure_get_string(st, "format") : NULL;
    if (b && b->pts != G_MAXUINT64 && gst.buffer_map(b, &map, GST_MAP_READ)) {
        g_autofree char *raw = g_strndup((const char *)map.data, map.size);
        g_autofree char *text = g_utf8_make_valid(raw, -1);
        gst.buffer_unmap(b, &map);
        Cue *c = g_new(Cue, 1);
        c->from = (gint64)b->pts;
        c->to = c->from + (b->duration != G_MAXUINT64 ? (gint64)b->duration
                                                      : 4 * GST_SECOND);
        c->text = !g_strcmp0(format, "utf8") ? g_strstrip(g_strdup(text))
                                             : plain_cue(text);
        g_mutex_lock(&p->lock);
        g_ptr_array_add(p->new_cues, c);
        if (!p->cue_idle)
            p->cue_idle = g_idle_add_full(G_PRIORITY_DEFAULT, cues_arrived, p, NULL);
        g_mutex_unlock(&p->lock);
    }
    gst.mini_object_unref(s);
    return GST_FLOW_OK;
}

/* ---- state ------------------------------------------------------------------------ */

char *format_clock(gint64 at, gint64 length)
{
    char s[2][24];
    for (int i = 0; i < 2; i++) {
        int n = (int)(MAX(i ? length : at, 0) / GST_SECOND);
        if (n >= 3600)
            g_snprintf(s[i], sizeof s[i], "%d:%02d:%02d", n / 3600, n / 60 % 60, n % 60);
        else
            g_snprintf(s[i], sizeof s[i], "%d:%02d", n / 60, n % 60);
    }
    return length > 0 ? g_strdup_printf("%s / %s", s[0], s[1]) : g_strdup(s[0]);
}

const PlayerState *player_state(Player *p)
{
    return &p->state;
}

guint player_count(Player *p)
{
    return p->list->len;
}

const char *player_path(Player *p)
{
    return p->list->pdata[p->state.index];
}

static void find_words(Player *p)
{
    g_autoptr(GString) s = g_string_new(NULL);
    for (guint i = 0; p->cues && i < p->cues->len; i++) {
        const Cue *c = p->cues->pdata[i];
        if (c->from > p->state.at)
            break;
        if (p->state.at < c->to)
            g_string_append_printf(s, "%s%s", s->len ? "\n" : "", c->text);
    }
    set_text(&p->words, &p->state.words, s->str);
}

static gboolean tick(gpointer data)
{
    Player *p = data;
    const PlayerState before = p->state;
    if (!p->pipe || p->failed || !p->ready)
        return G_SOURCE_CONTINUE;
    if (p->state.length <= 0)
        gst.element_query_duration(p->pipe, GST_FORMAT_TIME, &p->state.length);
    if (p->seek_to < 0 &&
        gst.element_query_position(p->pipe, GST_FORMAT_TIME, &p->state.at)) {
        find_words(p);
        /* It plays, but without a part of the file. */
        if (p->missing && !p->told && p->state.at > GST_SECOND / 2) {
            p->told = true;
            if (p->state.waits)     /* no picture will come */
                set_text(&p->problem, &p->state.problem, p->missing);
            else
                toast("%s", p->missing);
            p->state.waits = false;
        }
    }
    if (p->state.plays)
        guard_activity();           /* watching is using */
    if (p->state.at != before.at || p->state.length != before.length ||
        p->state.words != before.words || p->state.waits != before.waits)
        changed(p);
    return G_SOURCE_CONTINUE;
}

void player_play(Player *p, bool on)
{
    if (!p->pipe || p->failed)
        return;
    p->state.plays = on;
    gst.element_set_state(p->pipe, on ? GST_STATE_PLAYING : GST_STATE_PAUSED);
    changed(p);
}

static void do_seek(Player *p, gint64 to, bool exact)
{
    if (!p->pipe || p->failed || !p->ready)
        return;
    gst.element_seek(p->pipe, p->speed, GST_FORMAT_TIME,
                     GST_SEEK_FLAG_FLUSH | (exact ? GST_SEEK_FLAG_ACCURATE
                                                  : GST_SEEK_FLAG_KEY_UNIT),
                     GST_SEEK_TYPE_SET, to, GST_SEEK_TYPE_NONE, -1);
}

static gint64 position(Player *p)
{
    gint64 at = 0;
    if (p->seek_to >= 0)
        return p->seek_to;
    if (p->pipe && p->ready)
        gst.element_query_position(p->pipe, GST_FORMAT_TIME, &at);
    return at;
}

/* A slider sends many positions; only the last of them needs to be exact. */
static gboolean seek_settled(gpointer data)
{
    Player *p = data;
    p->seek_timer = 0;
    do_seek(p, p->seek_to, true);
    p->seek_to = -1;
    return G_SOURCE_REMOVE;
}

void player_seek(Player *p, gint64 to)
{
    if (p->state.length > 0)
        to = MIN(to, p->state.length);
    p->state.at = p->seek_to = MAX(to, 0);
    if (!p->seek_timer)
        do_seek(p, p->seek_to, false);
    g_clear_handle_id(&p->seek_timer, g_source_remove);
    p->seek_timer = g_timeout_add(120, seek_settled, p);
    changed(p);
}

void player_skip(Player *p, gint64 by)
{
    player_seek(p, position(p) + by);
}

void player_volume_changed(Player *p)
{
    double x = settings.volume / 100.0;
    if (p->pipe)
        g_object_set(p->pipe, "volume", x * x * x, NULL);   /* as loud as it looks */
}

/* ---- the next one -------------------------------------------------------------------- */

static void go_to(Player *p, int step)
{
    guint n = p->list->len;
    p->state.index = (p->state.index + n + (guint)((int)n + step)) % n;
    load(p);
}

void player_next(Player *p, int step)
{
    if (step < 0 && position(p) > 3 * GST_SECOND)
        player_seek(p, 0);
    else
        go_to(p, step);
}

static void on_eos(GstBus *bus, GstMessage *m, gpointer data)
{
    Player *p = data;
    const bool alone = p->list->len == 1;
    if (settings.repeat == REPEAT_ONE || (settings.repeat == REPEAT_ALL && alone)) {
        do_seek(p, 0, true);
    } else if (settings.repeat == REPEAT_ALL || p->state.index + 1 < p->list->len) {
        go_to(p, 1);
    } else {
        do_seek(p, 0, true);
        player_play(p, false);
    }
}

/* ---- messages from GStreamer ------------------------------------------------------------ */

static void fail(Player *p, const char *why)
{
    p->failed = true;
    p->state.plays = p->state.waits = false;
    if (p->pipe)
        gst.element_set_state(p->pipe, GST_STATE_NULL);
    set_text(&p->problem, &p->state.problem, why);
    changed(p);
}

static void on_error(GstBus *bus, GstMessage *m, gpointer data)
{
    Player *p = data;
    g_autoptr(GError) e = NULL;
    if (p->failed)
        return;                     /* told the reason already */
    gst.message_parse_error(m, &e, NULL);
    g_autofree char *damage = vault_last_damage(p->vault);
    g_autofree char *here = g_strconcat(player_path(p), ": ", NULL);
    fail(p, vault_is_locked(p->vault) ? "The vault is locked."
            : p->missing ? p->missing
            : damage && g_str_has_prefix(damage, here) ? error_advice(-EIO)
            : e ? e->message : "This file cannot be played.");
}

/* Whether the plugin that is missing is one that stay_offline() has taken out. */
static bool is_list_of_addresses(const GstStructure *s)
{
    static const char *const types[] = {
        "application/x-hls", "application/dash+xml", "application/vnd.ms-sstr+xml",
        "application/sdp", "application/x-rtsp-sdp", "text/uri-list", NULL};
    const GValue *detail = gst.structure_get_value(s, "detail");
    GstCaps *caps = detail && G_VALUE_HOLDS_BOXED(detail) ? g_value_get_boxed(detail) : NULL;
    const GstStructure *st = caps ? gst.caps_get_structure(caps, 0) : NULL;
    return st && g_strv_contains(types, gst.structure_get_name(st));
}

static void on_element(GstBus *bus, GstMessage *m, gpointer data)
{
    Player *p = data;
    const GstStructure *s = gst.message_get_structure(m);
    if (!s || strcmp(gst.structure_get_name(s), "missing-plugin"))
        return;
    const char *what = gst.structure_get_string(s, "name");
    /* An error follows, unless it goes on without that part; see tick(). */
    g_free(p->missing);
    if (is_list_of_addresses(s)) {
        p->missing = g_strdup("There is no film or music in this file, only the addresses of "
                              "some on the network. TuxFS never goes there.");
        return;
    }
    p->missing = g_strdup_printf(
        "GStreamer has no %s.\n%s", what ? what : "plugin for this file",
        g_getenv("TUXFS_BUNDLE")
            ? "It is not part of this version of TuxFS."
            : by_system("Most formats work with the packages gstreamer1.0-libav and "
                        "gstreamer1.0-plugins-bad.",
                        "Most formats work with the packages gstreamer1-plugin-libav and, from "
                        "RPM Fusion, ffmpeg-libs.",
                        "Most formats work with the packages gst-libav and gst-plugins-bad.",
                        "Most formats work with the “libav” and “bad” plugins of GStreamer."));
}

static void on_ready(GstBus *bus, GstMessage *m, gpointer data)
{
    ((Player *)data)->ready = true;
}

static void on_duration(GstBus *bus, GstMessage *m, gpointer data)
{
    ((Player *)data)->state.length = 0;     /* ask again */
}

/* The title of a piece of music would be passed on to the sound server, where any other
 * program can read it. It is only for this window. */
static int keep_tags(GstPad *pad, GstPadProbeInfo *info, gpointer player)
{
    GstEvent *e = info->data;
    GstTagList *tags = NULL;
    if (g_strcmp0(gst.event_type_get_name(e->type), "tag"))
        return GST_PAD_PROBE_OK;
    gst.event_parse_tag(e, &tags);
    if (tags)
        gst.element_post_message(player,
                                 gst.message_new_tag(player, gst.mini_object_ref(tags)));
    return GST_PAD_PROBE_DROP;
}

static bool take_tag(char **to, const char **shown, const GstTagList *tags, const char *tag)
{
    g_autofree char *s = NULL;
    return gst.tag_list_get_string(tags, tag, &s) && *s && set_text(to, shown, s);
}

static void on_tag(GstBus *bus, GstMessage *m, gpointer data)
{
    Player *p = data;
    GstTagList *tags = NULL;
    GstSample *s = NULL;
    GstMapInfo map;
    gst.message_parse_tag(m, &tags);
    if (!tags)
        return;
    if (!p->video) {
        bool news = take_tag(&p->artist, &p->state.artist, tags, "artist");
        news = take_tag(&p->album, &p->state.album, tags, "album") || news;
        news = take_tag(&p->title, &p->state.title, tags, "title") || news;
        if (news)
            changed(p);
        if (gst.tag_list_get_sample(tags, "image", &s) && s) {
            GstBuffer *b = gst.sample_get_buffer(s);
            if (b && gst.buffer_map(b, &map, GST_MAP_READ)) {
                g_autoptr(GBytes) image = g_bytes_new(map.data, map.size);
                gst.buffer_unmap(b, &map);
                p->funcs.cover(image, p->data);
            }
            gst.mini_object_unref(s);
        }
    }
    gst.mini_object_unref(tags);
}

/* ---- choices: speed, sound, subtitles ---------------------------------------------------- */

static void use_subtitles(Player *p, int which)
{
    g_autoptr(GBytes) data = NULL;
    p->subtitle = -1;
    if (which >= 0)
        g_clear_pointer(&p->cues, g_ptr_array_unref);
    if (which >= 0 && which < (int)p->subtitles->len &&
        !vault_load(p->vault, p->subtitles->pdata[which], 16 << 20, &data)) {
        p->cues = parse_subtitles(data);
        p->subtitle = which;
        if (!p->cues->len)
            toast("There is nothing to show in this subtitle file");
    }
    find_words(p);
}

/* "Film.mkv" goes with "Film.srt" and "Film.en.vtt". */
static void find_subtitles(Player *p)
{
    static const char *const types[] = {".srt", ".vtt", ".ass", ".ssa", NULL};
    g_autofree char *dir = vault_path_parent(player_path(p));
    const char *name = vault_path_name(player_path(p));
    const char *dot = strrchr(name, '.');
    g_autofree char *stem = dot ? g_strndup(name, (gsize)(dot - name)) : g_strdup(name);
    GPtrArray *l;
    g_ptr_array_set_size(p->subtitles, 0);
    if (!p->video || !*stem || vault_list(p->vault, dir, false, &l))
        return;
    for (guint i = 0; i < l->len; i++) {
        const VaultEntry *e = l->pdata[i];
        const char *ext = strrchr(e->name, '.');
        g_autofree char *lower = ext ? g_ascii_strdown(ext, -1) : NULL;
        if (lower && g_strv_contains(types, lower) && g_str_has_prefix(e->name, stem) &&
            e->name[strlen(stem)] == '.')
            g_ptr_array_add(p->subtitles, vault_path_join(dir, e->name));
    }
    g_ptr_array_unref(l);
}

static void set_text_track(Player *p, int which)
{
    guint flags = 0;
    p->text_track = which;
    g_clear_pointer(&p->cues, g_ptr_array_unref);
    g_object_get(p->pipe, "flags", &flags, NULL);
    flags = which >= 0 ? flags | GST_PLAY_FLAG_TEXT
                       : flags & ~(guint)GST_PLAY_FLAG_TEXT;
    if (which >= 0)
        g_object_set(p->pipe, "current-text", which, NULL);
    g_object_set(p->pipe, "flags", flags, NULL);
}

void player_choose(Player *p, const char *what, const char *id)
{
    if (!p->pipe || p->failed)
        return;
    if (g_str_equal(what, "speed")) {
        p->speed = g_ascii_strtod(id, NULL);
        do_seek(p, position(p), true);
    } else if (g_str_equal(what, "audio")) {
        p->audio_track = atoi(id);
        g_object_set(p->pipe, "current-audio", p->audio_track, NULL);
    } else {                        /* "-" none, "t2" in the film, "f0" a file */
        set_text_track(p, *id == 't' ? atoi(id + 1) : -1);
        use_subtitles(p, *id == 'f' ? atoi(id + 1) : -1);
        changed(p);
    }
}

/* "English", or "2" if the film does not say. */
static char *track_name(Player *p, const char *signal, int i)
{
    GstTagList *tags = NULL;
    g_autofree char *title = NULL, *language = NULL;
    g_signal_emit_by_name(p->pipe, signal, i, &tags);
    if (tags) {
        gst.tag_list_get_string(tags, "title", &title);
        if (!gst.tag_list_get_string(tags, "language-name", &language))
            gst.tag_list_get_string(tags, "language-code", &language);
        gst.mini_object_unref(tags);
    }
    if (title && language)
        return g_strdup_printf("%d: %s (%s)", i + 1, title, language);
    if (title || language)
        return g_strdup_printf("%d: %s", i + 1, title ? title : language);
    return g_strdup_printf("Track %d", i + 1);
}

static void choice_free(gpointer data)
{
    PlayerChoice *c = data;
    g_free(c->id);
    g_free(c->label);
    g_free(c);
}

/* Takes over both texts. */
static void add_choice(GPtrArray *a, char *id, char *label, bool chosen)
{
    PlayerChoice *c = g_new(PlayerChoice, 1);
    *c = (PlayerChoice){id, label, chosen};
    g_ptr_array_add(a, c);
}

GPtrArray *player_choices(Player *p, const char *what)
{
    static const char *const speeds[] = {"0.5", "0.75", "1", "1.25", "1.5", "2"};
    GPtrArray *a = g_ptr_array_new_with_free_func(choice_free);
    int n_audio = 0, n_text = 0;
    if (p->pipe && !p->failed && p->ready)
        g_object_get(p->pipe, "n-audio", &n_audio, "n-text", &n_text, NULL);
    if (g_str_equal(what, "speed")) {
        for (guint i = 0; i < G_N_ELEMENTS(speeds); i++)
            add_choice(a, g_strdup(speeds[i]), g_strconcat(speeds[i], "×", NULL),
                       p->speed == g_ascii_strtod(speeds[i], NULL));
    } else if (g_str_equal(what, "audio") && n_audio > 1) {
        for (int i = 0; i < n_audio; i++)
            add_choice(a, g_strdup_printf("%d", i), track_name(p, "get-audio-tags", i),
                       i == p->audio_track);
    } else if (g_str_equal(what, "text") && (n_text || p->subtitles->len)) {
        add_choice(a, g_strdup("-"), g_strdup("None"), p->subtitle < 0 && p->text_track < 0);
        for (int i = 0; i < n_text; i++)
            add_choice(a, g_strdup_printf("t%d", i), track_name(p, "get-text-tags", i),
                       i == p->text_track);
        for (guint i = 0; i < p->subtitles->len; i++)
            add_choice(a, g_strdup_printf("f%u", i),
                       display_name(vault_path_name(p->subtitles->pdata[i])),
                       (int)i == p->subtitle);
    }
    return a;
}

/* ---- loading a file ------------------------------------------------------------------------ */

typedef struct {
    Player     *p;
    GstElement *pipe;
} Ending;

static void ending_work(gpointer data)
{
    Ending *e = data;
    gst.element_set_state(e->pipe, GST_STATE_NULL);
    gst.object_unref(e->pipe);
}

static void ending_done(gpointer data)
{
    Ending *e = data;
    player_unref(e->p);
    g_free(e);
}

static void unload(Player *p)
{
    if (!p->pipe)
        return;
    g_signal_handlers_disconnect_by_data(p->bus, p);
    gst.bus_remove_signal_watch(p->bus);
    gst.object_unref(p->bus);
    g_signal_handlers_disconnect_by_data(p->sink, p);
    g_signal_handlers_disconnect_by_data(p->text_sink, p);
    /* This ends its threads. One that does not come to anything is not waited for. */
    Ending e = {p, p->pipe};
    if (p->ready || p->failed) {
        ending_work(&e);
    } else {
        p->refs++;
        run_async(ending_work, ending_done, g_memdup2(&e, sizeof e));
    }
    p->pipe = NULL;
    p->ready = false;
    g_mutex_lock(&p->lock);
    p->sink = NULL;
    g_clear_pointer(&p->frame, g_bytes_unref);
    g_ptr_array_set_size(p->new_cues, 0);
    g_mutex_unlock(&p->lock);
    g_clear_handle_id(&p->frame_idle, g_source_remove);
    g_clear_handle_id(&p->cue_idle, g_source_remove);
    g_clear_pointer(&p->missing, g_free);
}

static void load(Player *p)
{
    int error = 0;
    unload(p);
    g_clear_handle_id(&p->seek_timer, g_source_remove);
    p->seek_to = -1;
    p->speed = 1;
    p->failed = p->told = false;
    p->audio_track = 0;
    p->state.at = p->state.length = 0;
    p->state.waits = p->video;
    p->state.plays = true;
    set_text(&p->problem, &p->state.problem, NULL);
    set_text(&p->title, &p->state.title, NULL);
    set_text(&p->artist, &p->state.artist, NULL);
    set_text(&p->album, &p->state.album, NULL);
    set_text(&p->words, &p->state.words, "");
    if (!p->closed) {
        p->funcs.picture(NULL, 0, 0, p->data);
        p->funcs.loaded(p->data);
    }
    p->pipe = pipe_new(p->vault, player_path(p), "BGRA", &p->sink, &error);
    if (!p->pipe) {
        fail(p, error_advice(error));
        return;
    }
    GstElement *speaker = gst.element_factory_make("autoaudiosink", NULL);
    GstPad *pad = gst.element_get_static_pad(speaker, "sink");
    if (pad) {
        gst.pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, keep_tags, p->pipe, NULL);
        gst.object_unref(pad);
    }
    g_object_set(p->pipe, "audio-sink", speaker, NULL);
    GstElement *tempo = gst.element_factory_make("scaletempo", NULL);
    if (tempo)                      /* keeps voices at their height */
        g_object_set(p->pipe, "audio-filter", tempo, NULL);
    g_object_set(p->sink, "emit-signals", TRUE, NULL);
    g_signal_connect(p->sink, "new-sample", G_CALLBACK(new_sample), p);
    g_signal_connect(p->sink, "new-preroll", G_CALLBACK(new_preroll), p);
    /* As text instead of drawn into the pictures, which would take yet another
     * plugin. */
    GstCaps *caps = gst.caps_from_string("text/x-raw, format=(string){utf8, pango-markup}");
    p->text_sink = gst.element_factory_make("appsink", NULL);
    g_object_set(p->text_sink, "caps", caps, "sync", FALSE, "async", FALSE,
                 "emit-signals", TRUE, NULL);
    gst.mini_object_unref(caps);
    g_signal_connect(p->text_sink, "new-sample", G_CALLBACK(new_text), p);
    g_object_set(p->pipe, "text-sink", p->text_sink, NULL);
    p->bus = gst.element_get_bus(p->pipe);
    gst.bus_add_signal_watch(p->bus);
    g_signal_connect(p->bus, "message::error", G_CALLBACK(on_error), p);
    g_signal_connect(p->bus, "message::async-done", G_CALLBACK(on_ready), p);
    g_signal_connect(p->bus, "message::eos", G_CALLBACK(on_eos), p);
    g_signal_connect(p->bus, "message::element", G_CALLBACK(on_element), p);
    g_signal_connect(p->bus, "message::tag", G_CALLBACK(on_tag), p);
    g_signal_connect(p->bus, "message::duration-changed", G_CALLBACK(on_duration), p);
    player_volume_changed(p);
    find_subtitles(p);
    set_text_track(p, p->subtitles->len ? -1 : 0);
    use_subtitles(p, 0);
    player_play(p, true);
}

static gboolean first_load(gpointer data)
{
    ((Player *)data)->timer = g_timeout_add(100, tick, data);
    load(data);
    return G_SOURCE_REMOVE;
}

Player *player_new(Vault *v, GPtrArray *paths, guint index, bool video,
                   const PlayerFuncs *funcs, gpointer data)
{
    Player *p = g_new0(Player, 1);
    p->refs = 1;
    p->vault = vault_ref(v);
    p->list = paths;
    p->state.index = MIN(index, paths->len - 1);
    p->video = video;
    p->funcs = *funcs;
    p->data = data;
    p->seek_to = p->text_track = p->subtitle = -1;
    p->speed = 1;
    p->subtitles = g_ptr_array_new_with_free_func(g_free);
    p->new_cues = g_ptr_array_new_with_free_func(cue_free);
    g_mutex_init(&p->lock);
    set_text(&p->words, &p->state.words, "");
    p->state.waits = video;
    p->state.plays = true;
    /* Not now, as the caller is not ready for the functions yet. */
    p->timer = g_idle_add_full(G_PRIORITY_DEFAULT, first_load, p, NULL);
    return p;
}

void player_free(Player *p)
{
    p->closed = true;
    unload(p);
    g_clear_handle_id(&p->timer, g_source_remove);
    g_clear_handle_id(&p->seek_timer, g_source_remove);
    player_unref(p);
}
