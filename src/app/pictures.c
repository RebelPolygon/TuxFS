/* TuxFS - HEIC, AVIF and JPEG XL pictures, if libheif and libjxl are installed.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phones and cameras make these, but not every toolkit has a plugin for them. Like
 * GStreamer, the libraries are loaded at run time. What is declared here has been the same
 * since libheif 1.3 and libjxl 0.7.
 *
 * JPEG XL can also take up a JPEG file as it is, in less space, together with all that it
 * takes to make the very same file again. convert.c uses that. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "core/crypto.h"
#include "play.h"

/* Pixels. They take 4 bytes each; of those above LARGE, only one at a time is decoded. */
#define MOST    (128 << 20)
#define LARGE   (16 << 20)

typedef struct {
    const char *name;
    gpointer   *to;
} Symbol;

static bool load(void *lib, const Symbol *symbols, guint n)
{
    for (guint i = 0; lib && i < n; i++)
        if (!(*symbols[i].to = dlsym(lib, symbols[i].name)))
            return false;
    return lib != NULL;
}

/* ---- HEIC and AVIF ------------------------------------------------------------------ */

typedef struct {
    int         code, subcode;
    const char *message;
} HeifError;
enum { HEIF_RGB = 1, HEIF_RGBA_PIXELS = 11, HEIF_ALL_CHANNELS = 10, HEIF_H265 = 1 };

static struct {
    gpointer  (*context_alloc)(void);
    void      (*context_free)(gpointer);
    HeifError (*context_read_from_memory_without_copy)(gpointer, const void *, size_t,
                                                       gconstpointer);
    HeifError (*context_get_primary_image_handle)(gpointer, gpointer *);
    int       (*have_decoder_for_format)(int);
    int       (*image_handle_get_width)(gconstpointer);
    int       (*image_handle_get_height)(gconstpointer);
    void      (*image_handle_release)(gconstpointer);
    HeifError (*decode_image)(gconstpointer, gpointer *, int, int, gconstpointer);
    int       (*image_get_width)(gconstpointer, int);
    int       (*image_get_height)(gconstpointer, int);
    const guint8 *(*image_get_plane_readonly)(gconstpointer, int, int *);
    void      (*image_release)(gconstpointer);
} heif;

static gpointer load_heif(gpointer unused)
{
#define F(name) {"heif_" #name, (gpointer *)&heif.name}
    static const Symbol symbols[] = {
        F(context_alloc), F(context_free), F(context_read_from_memory_without_copy),
        F(context_get_primary_image_handle), F(have_decoder_for_format),
        F(image_handle_get_width),
        F(image_handle_get_height), F(image_handle_release), F(decode_image),
        F(image_get_width), F(image_get_height), F(image_get_plane_readonly),
        F(image_release)};
#undef F
    void *lib = dlopen("libheif.so.1", RTLD_NOW | RTLD_LOCAL);
    return GINT_TO_POINTER(load(lib, symbols, G_N_ELEMENTS(symbols)));
}

static bool is_heif(const guint8 *start)
{
    static const char *const brands[] = {"heic", "heix", "heim", "heis", "hevc", "hevx",
                                         "mif1", "msf1", "avif", "avis", NULL};
    g_autofree char *brand = g_strndup((const char *)start + 8, 4);
    return !memcmp(start + 4, "ftyp", 4) && g_strv_contains(brands, brand);
}

/* Without the gaps that there may be between the lines. */
static GBytes *heif_pixels(gconstpointer image, int *w, int *h)
{
    int stride = 0;
    const guint8 *p = heif.image_get_plane_readonly(image, HEIF_ALL_CHANNELS, &stride);
    *w = heif.image_get_width(image, HEIF_ALL_CHANNELS);
    *h = heif.image_get_height(image, HEIF_ALL_CHANNELS);
    if (!p || *w <= 0 || *h <= 0 || stride < *w * 4)
        return NULL;
    const gsize line = (gsize)*w * 4;
    guint8 *all = g_try_malloc(line * (gsize)*h);
    for (int y = 0; all && y < *h; y++)
        memcpy(all + (gsize)y * line, p + (gsize)y * (gsize)stride, line);
    return all ? g_bytes_new_take(all, line * (gsize)*h) : NULL;
}

static GMutex one_large;

static bool heif_available(void)
{
    static GOnce once = G_ONCE_INIT;
    return g_once(&once, load_heif, NULL) != NULL;
}

static GBytes *heif_decode(const void *data, gsize n, int *w, int *h)
{
    GBytes *pixels = NULL;
    gpointer handle = NULL, image = NULL;
    if (!heif_available())
        return NULL;
    gpointer c = heif.context_alloc();
    if (!heif.context_read_from_memory_without_copy(c, data, n, NULL).code &&
        !heif.context_get_primary_image_handle(c, &handle).code) {
        const gint64 size = (gint64)heif.image_handle_get_width(handle) *
                            heif.image_handle_get_height(handle);
        if (size > LARGE)
            g_mutex_lock(&one_large);
        /* It is turned as the file says. */
        if (size <= MOST &&
            !heif.decode_image(handle, &image, HEIF_RGB, HEIF_RGBA_PIXELS, NULL).code) {
            pixels = heif_pixels(image, w, h);
            heif.image_release(image);
        }
        if (size > LARGE)
            g_mutex_unlock(&one_large);
        heif.image_handle_release(handle);
    }
    heif.context_free(c);
    return pixels;
}

/* ---- JPEG XL ------------------------------------------------------------------------ */

typedef int  (*JxlInit)(gpointer jxl, size_t threads);
typedef void (*JxlWork)(gpointer jxl, guint32 value, size_t thread);
typedef int  (*JxlRunner)(gpointer own, gpointer jxl, JxlInit init, JxlWork work,
                          guint32 from, guint32 to);
typedef struct {
    guint32 channels;
    int     type, endianness;
    size_t  align;
} JxlFormat;
/* Both structs of the library are longer than what is used of them here. */
typedef union {
    struct {
        guint32 have_container, width, height, before[10], colours;
    };
    double room[64];
} JxlInfo;
typedef union {
    int    color_space;
    double room[64];
} JxlColours;
enum { JXL_WANTS_BUFFER = 5, JXL_WANTS_MORE_JPEG = 6, JXL_INFO = 0x40, JXL_COLOURS = 0x100,
       JXL_PICTURE = 0x1000, JXL_HAS_JPEG = 0x2000 };
enum { JXL_WRITTEN = 0, JXL_HAS_MORE = 2 };     /* what the encoder says */
enum { JXL_BYTES = 2 };

static struct {
    guint32  (*DecoderVersion)(void);       /* 7000 is 0.7 */
    gpointer (*DecoderCreate)(gconstpointer);
    void     (*DecoderDestroy)(gpointer);
    int      (*DecoderSetParallelRunner)(gpointer, JxlRunner, gpointer);
    int      (*DecoderSubscribeEvents)(gpointer, int);
    int      (*DecoderSetInput)(gpointer, const guint8 *, size_t);
    int      (*DecoderProcessInput)(gpointer);
    int      (*DecoderGetBasicInfo)(gconstpointer, JxlInfo *);
    int      (*DecoderImageOutBufferSize)(gconstpointer, const JxlFormat *, size_t *);
    int      (*DecoderSetImageOutBuffer)(gpointer, const JxlFormat *, void *, size_t);
    int      (*DecoderSetPreferredColorProfile)(gpointer, const JxlColours *);
    int      (*DecoderSetJPEGBuffer)(gpointer, guint8 *, size_t);
    size_t   (*DecoderReleaseJPEGBuffer)(gpointer);
    gpointer (*EncoderCreate)(gconstpointer);
    void     (*EncoderDestroy)(gpointer);
    int      (*EncoderSetParallelRunner)(gpointer, JxlRunner, gpointer);
    int      (*EncoderStoreJPEGMetadata)(gpointer, int);
    gpointer (*EncoderFrameSettingsCreate)(gpointer, gconstpointer);
    int      (*EncoderFrameSettingsSetOption)(gpointer, int, gint64);
    int      (*EncoderAddJPEGFrame)(gconstpointer, const guint8 *, size_t);
    void     (*EncoderCloseInput)(gpointer);
    int      (*EncoderProcessOutput)(gpointer, guint8 **, size_t *);
    void     (*ColorEncodingSetToSRGB)(JxlColours *, int);
} jxl;

static gpointer load_jxl(gpointer unused)
{
#define F(name) {"Jxl" #name, (gpointer *)&jxl.name}
    static const Symbol symbols[] = {
        F(DecoderVersion), F(DecoderCreate), F(DecoderDestroy), F(DecoderSetParallelRunner),
        F(DecoderSubscribeEvents), F(DecoderSetInput), F(DecoderProcessInput),
        F(DecoderGetBasicInfo), F(DecoderImageOutBufferSize), F(DecoderSetImageOutBuffer),
        F(DecoderSetPreferredColorProfile), F(DecoderSetJPEGBuffer),
        F(DecoderReleaseJPEGBuffer), F(EncoderCreate), F(EncoderDestroy),
        F(EncoderSetParallelRunner), F(EncoderStoreJPEGMetadata),
        F(EncoderFrameSettingsCreate), F(EncoderFrameSettingsSetOption),
        F(EncoderAddJPEGFrame), F(EncoderCloseInput),
        F(EncoderProcessOutput), F(ColorEncodingSetToSRGB)};
#undef F
    void *lib = dlopen("libjxl.so.1", RTLD_NOW | RTLD_LOCAL);
    /* Until its version 1, each version has another name. */
    for (int i = 20; !lib && i >= 7; i--) {
        g_autofree char *name = g_strdup_printf("libjxl.so.0.%d", i);
        lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    }
    return GINT_TO_POINTER(load(lib, symbols, G_N_ELEMENTS(symbols)));
}

bool jxl_available(void)
{
    static GOnce once = G_ONCE_INIT;
    return g_once(&once, load_jxl, NULL) != NULL;
}

static bool is_jxl(const guint8 *start)
{
    static const guint8 file[] = {0, 0, 0, 12, 'J', 'X', 'L', ' ', 13, 10, 0x87, 10};
    return (start[0] == 0xff && start[1] == 0x0a) || !memcmp(start, file, sizeof file);
}

/* The library leaves it to the program to use several threads. */
typedef struct {
    gpointer jxl;
    JxlWork  work;
    gint     next, thread;
    guint32  to;
} JxlJob;

static gpointer jxl_thread(gpointer data)
{
    JxlJob *j = data;
    const size_t thread = (size_t)g_atomic_int_add(&j->thread, 1);
    for (;;) {
        const guint32 value = (guint32)g_atomic_int_add(&j->next, 1);
        if (value >= j->to)
            return NULL;
        j->work(j->jxl, value, thread);
    }
}

static int jxl_run(gpointer unused, gpointer own, JxlInit init, JxlWork work, guint32 from,
                   guint32 to)
{
    GThread *threads[15];
    const guint n = to > from ? MIN(MIN(to - from, g_get_num_processors()), 16) : 1;
    JxlJob j = {own, work, (gint)from, 0, to};
    int error = init(own, n);
    if (error)
        return error;
    for (guint i = 0; i + 1 < n; i++)
        threads[i] = g_thread_new("jxl", jxl_thread, &j);
    jxl_thread(&j);
    for (guint i = 0; i + 1 < n; i++)
        g_thread_join(threads[i]);
    return 0;
}

static GBytes *jxl_decode(const guint8 *data, gsize n, int *w, int *h)
{
    static const JxlFormat format = {4, JXL_BYTES, 0, 0};
    JxlInfo info = {0};
    guint8 *pixels = NULL;
    size_t size = 0;
    bool large = false, done = false;
    if (!jxl_available())
        return NULL;
    gpointer d = jxl.DecoderCreate(NULL);
    jxl.DecoderSetParallelRunner(d, jxl_run, NULL);
    jxl.DecoderSubscribeEvents(d, JXL_INFO | JXL_COLOURS | JXL_PICTURE);
    jxl.DecoderSetInput(d, data, n);
    for (bool go_on = true; go_on;) {
        int event = jxl.DecoderProcessInput(d);
        JxlColours srgb = {0};
        go_on = false;
        if (event == JXL_INFO && !jxl.DecoderGetBasicInfo(d, &info)) {
            const guint64 all = (guint64)info.width * info.height;
            large = all > LARGE;
            if (large)
                g_mutex_lock(&one_large);
            go_on = all && all <= MOST;
        } else if (event == JXL_COLOURS) {
            /* Else it might be linear, and look far too dark. */
            jxl.ColorEncodingSetToSRGB(&srgb, info.colours == 1);
            jxl.DecoderSetPreferredColorProfile(d, &srgb);
            go_on = true;
        } else if (event == JXL_WANTS_BUFFER && !pixels) {
            go_on = !jxl.DecoderImageOutBufferSize(d, &format, &size) &&
                    size == (size_t)info.width * info.height * 4 &&
                    (pixels = g_try_malloc(size)) &&
                    !jxl.DecoderSetImageOutBuffer(d, &format, pixels, size);
        } else {
            done = event == JXL_PICTURE;    /* the first one, if it moves */
        }
    }
    jxl.DecoderDestroy(d);
    if (large)
        g_mutex_unlock(&one_large);
    if (!done) {
        g_free(pixels);
        return NULL;
    }
    *w = (int)info.width;
    *h = (int)info.height;
    return g_bytes_new_take(pixels, size);
}

/* ---- JPEG files as JPEG XL ---------------------------------------------------------------- */

static GBytes *cannot(GError **error, const char *why)
{
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, why);
    return NULL;
}

static const char unusual[] = "JPEG XL cannot take up this file without loss. It may be damaged, "
                              "or of an unusual kind.";
static const char no_way_back[] = "It is not possible to get back exactly the old JPEG file.";

static guint64 big_endian(const guint8 *p, int n)
{
    guint64 v = 0;
    while (n--)
        v = v << 8 | *p++;
    return v;
}

/* A file in a vault, or one in memory. */
typedef struct {
    VaultFile *file;
    GBytes    *bytes;
} Source;

static gsize look_at(const Source *s, guint64 at, void *to, gsize n)
{
    if (s->file) {
        ssize_t got = at < G_MAXINT64 ? vault_file_read(s->file, to, n, (off_t)at) : 0;
        return got > 0 ? (gsize)got : 0;
    }
    gsize size;
    const guint8 *p = g_bytes_get_data(s->bytes, &size);
    n = at < size ? MIN(n, size - at) : 0;
    memcpy(to, p + (n ? at : 0), n);
    return n;
}

/* A JPEG file is a row of segments, each with a mark, 0xff and one more byte, and its length.
 * One of the first describes the picture. Returns how many pixels that has, or 0 if it is no
 * kind that JPEG XL can take up: those with 8 bits, with one or three colours, with Huffman
 * coding, and with at most twice as many samples of one colour as of the others. */
static guint64 jpeg_pixels(const Source *s)
{
    guint8 h[19];
    guint64 at = 2;
    bool rgb = false;
    if (look_at(s, 0, h, 2) != 2 || h[0] != 0xff || h[1] != 0xd8)
        return 0;
    for (int i = 0; i < 1000; i++) {
        const gsize n = look_at(s, at, h, sizeof h);
        if (n < 4 || h[0] != 0xff)
            return 0;
        const guint8 mark = h[1], *colour = h + 10;
        if (mark == 0xee && n >= 16 && !memcmp(h + 4, "Adobe", 5))
            rgb = !h[15];
        if (mark >= 0xc0 && mark <= 0xc2) {
            const int colours = h[9];
            if (n < sizeof h || h[4] != 8 || (colours != 1 && colours != 3))
                return 0;
            rgb = rgb || (colour[0] == 'R' && colour[3] == 'G' && colour[6] == 'B');
            for (int c = 0; c < colours; c++) {
                const guint8 across = colour[c * 3 + 1] >> 4, down = colour[c * 3 + 1] & 15;
                if (across < 1 || across > 2 || down < 1 || down > 2 ||
                    (rgb && colour[c * 3 + 1] != colour[1]))
                    return 0;
            }
            return big_endian(h + 5, 2) * big_endian(h + 7, 2);
        }
        /* Before that, there may only be tables, comments, what programs add, and filling. */
        if (mark != 0xc4 && mark != 0xdb && mark != 0xdd && mark != 0xfe && mark != 0xff &&
            (mark & 0xf0) != 0xe0)
            return 0;
        at += mark == 0xff ? 1 : 2 + big_endian(h + 2, 2);
    }
    return 0;
}

/* Where the picture is at its end; 0 if the file is cut off before. */
static guint64 jpeg_end(const Source *s)
{
    const gsize part = 256 << 10;
    g_autofree guint8 *b = g_malloc(part);
    guint64 at = 0;
    gsize n, i = 2;
    while ((n = look_at(s, at, b, part)) > 1) {
        while (i + 1 < n) {
            const guint8 mark = b[i + 1];
            /* In the picture itself, 0xff is followed by 0 or by a mark without a length. */
            if (b[i] != 0xff || !mark || mark == 0xff || (mark & 0xf8) == 0xd0)
                i++;
            else if (mark == 0xd9)
                return at + i + 2;
            else if (i + 4 <= n)
                i += 2 + (gsize)big_endian(b + i + 2, 2);
            else
                break;
        }
        if (!i)
            return 0;
        at += i;
        i = 0;
    }
    return 0;
}

/* Several pictures can be converted at a time. For each pixel, that takes this many bytes of
 * memory. One may take half of what there is, all together a quarter. */
enum { TO_JXL = 26, TO_JPEG = 8 };

static guint64 memory_for_one(void)
{
    const guint64 all = (guint64)sysconf(_SC_PHYS_PAGES) * (guint64)sysconf(_SC_PAGESIZE);
    return MIN(all / 2, (guint64)MOST * TO_JXL);
}

static GMutex memory_lock;
static GCond memory_freed;
static guint64 memory_used;

static void memory_take(guint64 n)
{
    g_mutex_lock(&memory_lock);
    while (memory_used && memory_used + n > memory_for_one() / 2)
        g_cond_wait(&memory_freed, &memory_lock);
    memory_used += n;
    g_mutex_unlock(&memory_lock);
}

static void memory_give(guint64 n)
{
    g_mutex_lock(&memory_lock);
    memory_used -= n;
    g_cond_broadcast(&memory_freed);
    g_mutex_unlock(&memory_lock);
}

/* ---- the way back ---- */

/* By the first bytes of the picture data; 0 if they do not tell. */
static guint64 jxl_pixels(const guint8 *data, gsize n)
{
    JxlInfo info;
    guint64 pixels = 0;
    gpointer d = jxl.DecoderCreate(NULL);
    jxl.DecoderSubscribeEvents(d, JXL_INFO);
    jxl.DecoderSetInput(d, data, n);
    if (jxl.DecoderProcessInput(d) == JXL_INFO && !jxl.DecoderGetBasicInfo(d, &info))
        pixels = (guint64)info.width * info.height;
    jxl.DecoderDestroy(d);
    return pixels;
}

/* TuxFS puts the SHA-256 of the JPEG file at the end, in a box of its own. Other programs
 * skip that. */
#define SUM_BOX 56
static const guint8 sum_start[24] = {
    0, 0, 0, SUM_BOX, 'u', 'u', 'i', 'd', 0xe1, 0x20, 0x6a, 0x1d, 0x87, 0xee, 0x4c, 0xda,
    0x84, 0x67, 0x27, 0x02, 0x70, 0xaa, 0x22, 0xb7};

/* Since this version, the library can smooth large areas of the picture, and does so where all
 * colours have the same number of samples. Older versions can show that, but the JPEG file
 * that they make of it is a little different, and they do not notice. */
#define SMOOTHES 13000
enum { JXL_SMOOTHING = 42 };

typedef struct {
    bool    jpeg;                   /* all is there to make a JPEG file again */
    bool    smooth;                 /* or it may be */
    bool    summed;
    guint8  sum[32];
    guint64 pixels;
} WayBack;

/* A file is a row of boxes, each with its length and its name. False if it is no such file, or
 * if there is no way back. */
static bool look_back(const Source *s, WayBack *w)
{
    guint8 h[SUM_BOX], start[512], last;
    guint64 at = 0, len = 1;
    gsize n;
    int parts = 0;
    *w = (WayBack){.smooth = true};
    if (look_at(s, 0, h, 12) != 12 || memcmp(h + 4, "JXL ", 4))
        return false;
    for (int i = 0; len && (n = look_at(s, at, h, sizeof h)); i++) {
        gsize skip = 8;
        if (i == 1000 || n < 8)
            return false;
        len = big_endian(h, 4);
        if (len == 1 && n >= 16) {
            len = big_endian(h + 8, 8);
            skip = 16;
        }
        /* 0: it goes to the end of the file. Else it could be cut off. */
        if (len && (len < skip || len > G_MAXINT64 - at ||
                    look_at(s, at + len - 1, &last, 1) != 1))
            return false;
        if (!memcmp(h + 4, "jbrd", 4))
            w->jpeg = true;
        if (n == SUM_BOX && !memcmp(h, sum_start, sizeof sum_start)) {
            memcpy(w->sum, h + sizeof sum_start, sizeof w->sum);
            w->summed = true;
        }
        /* The picture is in one box, or in several that begin with a number. Then the first
         * one has its size, and the second one starts with a description: here, with nothing
         * else in it but that there is no smoothing. */
        const bool part = !memcmp(h + 4, "jxlp", 4);
        if (part || !memcmp(h + 4, "jxlc", 4)) {
            const gsize got = look_at(s, at + skip + (part ? 4 : 0), start, sizeof start);
            if (!parts)
                w->pixels = jxl_pixels(start, got);
            else if (parts == 1)
                w->smooth = got < 2 || start[0] != 0xe0 || (start[1] & 0x3f) != 0x1b;
            parts++;
        }
        at += len;
    }
    return w->jpeg && w->pixels && w->pixels <= memory_for_one() / TO_JPEG;
}

Outlook jxl_has_jpeg(VaultFile *f)
{
    WayBack w;
    if (!jxl_available() || !look_back(&(Source){.file = f}, &w))
        return WILL_NOT_WORK;
    return w.smooth && jxl.DecoderVersion() < SMOOTHES ? NEEDS_NEWER : WILL_WORK;
}

/* NULL if it is not exactly the same file. */
static GBytes *restore(GBytes *file, const WayBack *w)
{
    gsize n, room = 1 << 20, used = 0;
    const guint8 *data = g_bytes_get_data(file, &n);
    guint8 *jpeg = NULL, sum[32];
    bool done = false;
    gpointer d = jxl.DecoderCreate(NULL);
    jxl.DecoderSetParallelRunner(d, jxl_run, NULL);
    jxl.DecoderSubscribeEvents(d, JXL_HAS_JPEG | JXL_PICTURE);
    jxl.DecoderSetInput(d, data, n);
    for (bool go_on = true; go_on;) {
        int event = jxl.DecoderProcessInput(d);
        go_on = event == JXL_WANTS_MORE_JPEG || (event == JXL_HAS_JPEG && !jpeg);
        done = event == JXL_PICTURE;
        if (jpeg)
            used = room - jxl.DecoderReleaseJPEGBuffer(d);
        if (go_on) {
            room *= 2;
            jpeg = g_realloc(jpeg, room);
            jxl.DecoderSetJPEGBuffer(d, jpeg + used, room - used);
        }
    }
    jxl.DecoderDestroy(d);
    if (jpeg && done && used > 2 && jpeg[0] == 0xff && jpeg[1] == 0xd8) {
        sha256(jpeg, used, sum);
        if (!w->summed || !memcmp(sum, w->sum, sizeof sum))
            return g_bytes_new_take(jpeg, used);
    }
    g_free(jpeg);
    return NULL;
}

GBytes *jxl_to_jpeg(GBytes *file, GError **error)
{
    WayBack w;
    if (!jxl_available())
        return cannot(error, "The library libjxl is not installed.");
    if (!look_back(&(Source){.bytes = file}, &w))
        return cannot(error, no_way_back);
    if (w.smooth && jxl.DecoderVersion() < SMOOTHES)
        return cannot(error, "Version 0.13 or newer of the library libjxl is needed.");
    memory_take(w.pixels * TO_JPEG);
    GBytes *jpeg = restore(file, &w);
    memory_give(w.pixels * TO_JPEG);
    return jpeg ? jpeg : cannot(error, no_way_back);
}

/* ---- and there ---- */

static GBytes *from_jpeg(GBytes *file, GError **error)
{
    gsize n, room = 1 << 20;
    const guint8 *data = g_bytes_get_data(file, &n);
    guint8 *out = g_malloc(room), *next = out;
    size_t left = room;
    int state = -1;
    WayBack w;
    gpointer e = jxl.EncoderCreate(NULL);
    gpointer frame = jxl.EncoderFrameSettingsCreate(e, NULL);
    jxl.EncoderSetParallelRunner(e, jxl_run, NULL);
    /* All that it takes to make the same file again, with older versions, too. */
    jxl.EncoderStoreJPEGMetadata(e, 1);
    if ((jxl.DecoderVersion() < SMOOTHES ||
         !jxl.EncoderFrameSettingsSetOption(frame, JXL_SMOOTHING, 0)) &&
        !jxl.EncoderAddJPEGFrame(frame, data, n)) {
        jxl.EncoderCloseInput(e);
        /* Some room is left for the box at the end. */
        left -= SUM_BOX;
        while ((state = jxl.EncoderProcessOutput(e, &next, &left)) == JXL_HAS_MORE) {
            const gsize used = (gsize)(next - out);
            room *= 2;
            out = g_realloc(out, room);
            next = out + used;
            left = room - used - SUM_BOX;
        }
        memcpy(next, sum_start, sizeof sum_start);
        sha256(data, n, next + sizeof sum_start);
        next += SUM_BOX;
    }
    jxl.EncoderDestroy(e);
    g_autoptr(GBytes) made = g_bytes_new_take(out, (gsize)(next - out));
    if (state != JXL_WRITTEN)
        return cannot(error, unusual);
    /* Nobody has to believe it: is it really the same? */
    g_autoptr(GBytes) back =
        look_back(&(Source){.bytes = made}, &w) && w.summed ? restore(made, &w) : NULL;
    if (!back || !g_bytes_equal(back, file))
        return cannot(error, "The way back does not lead to exactly the same file.");
    return g_steal_pointer(&made);
}

GBytes *jxl_from_jpeg(GBytes *file, GError **error)
{
    const guint64 pixels = jpeg_pixels(&(Source){.bytes = file});
    if (!jxl_available())
        return cannot(error, "The library libjxl is not installed.");
    if (!pixels || pixels > memory_for_one() / TO_JXL)
        return cannot(error, pixels ? "The picture is too large." : unusual);
    memory_take(pixels * TO_JXL);
    GBytes *made = from_jpeg(file, error);
    memory_give(pixels * TO_JXL);
    return made;
}

/* Behind the picture there may be more, such as the film that some phones put there. JPEG XL
 * has room for this many bytes of it. */
#define MOST_BEHIND 4260096

Outlook jpeg_fits_jxl(VaultFile *f, bool whole)
{
    const Source s = {.file = f};
    const guint64 pixels = jpeg_pixels(&s);
    struct stat st;
    guint8 last[2];
    if (!pixels || pixels > memory_for_one() / TO_JXL)
        return WILL_NOT_WORK;
    if (!whole)
        return WILL_WORK;
    if (vault_file_stat(f, &st) || st.st_size < 4)
        return WILL_NOT_WORK;
    if (look_at(&s, (guint64)st.st_size - 2, last, 2) == 2 && last[0] == 0xff && last[1] == 0xd9)
        return WILL_WORK;
    const guint64 end = jpeg_end(&s);
    return end && (guint64)st.st_size - end <= MOST_BEHIND ? WILL_WORK : WILL_NOT_WORK;
}

/* A progressive picture, or one with its colours one after the other, has to be read to the
 * end before any of it can be drawn. Whatever is odd counts as such. */
bool jpeg_scales(GBytes *file)
{
    gsize n;
    const guint8 *p = g_bytes_get_data(file, &n);
    int colours = 0;
    if (n < 2 || p[0] != 0xff || p[1] != 0xd8)
        return false;
    for (gsize at = 2; at + 10 <= n && p[at] == 0xff;) {
        const guint8 m = p[at + 1];
        if (m == 0xda)
            return colours && p[at + 4] == colours;
        if (m == 0xc0 || m == 0xc1)
            colours = p[at + 9];
        else if (m < 0xc0 || (m > 0xc1 && m < 0xda && m != 0xc4))
            return false;
        at += m == 0xff ? 1 : 2 + (gsize)big_endian(p + at + 2, 2);
    }
    return false;
}

/* ------------------------------------------------------------------------------------- */

bool picture_is_special(const guint8 *start, gsize n)
{
    return n >= PICTURE_START && (is_heif(start) || is_jxl(start));
}

static const char jxl_missing[] = "JPEG XL pictures need the library libjxl.";

/* Some distributions leave out the decoder for H.265, which HEIC pictures are made with. */
static const char *heif_missing(bool h265)
{
#define NEEDED "HEIC and AVIF pictures need the library libheif."
    if (!heif_available())
        return by_system(NEEDED " Its packages are called libheif1, libheif-plugin-libde265 and "
                                "libheif-plugin-dav1d.",
                         NEEDED " Its package is called libheif. HEIC also needs the package "
                                "libheif-freeworld from RPM Fusion.",
                         NEEDED " Its package is called libheif.", NEEDED);
#undef NEEDED
#define NEEDED "HEIC pictures need a decoder for H.265."
    if (h265 && !heif.have_decoder_for_format(HEIF_H265))
        return by_system(NEEDED " It is in the package libheif-plugin-libde265.",
                         NEEDED " It is in the package libheif-freeworld from RPM Fusion.",
                         NEEDED " It is in the package libde265.",
                         NEEDED " The library libheif can use libde265 for that.");
#undef NEEDED
    return NULL;
}

static gpointer all_missing(gpointer unused)
{
    GString *s = g_string_new(heif_missing(true));
    if (!jxl_available())
        g_string_append_printf(s, "%s%s", s->len ? " " : "", jxl_missing);
    return g_string_free(s, !s->len);
}

const char *pictures_unavailable(void)
{
    static GOnce once = G_ONCE_INIT;
    return g_once(&once, all_missing, NULL);
}

const char *picture_problem(GBytes *file)
{
    gsize n;
    const guint8 *p = g_bytes_get_data(file, &n);
    if (n >= PICTURE_START && is_heif(p))
        return heif_missing(memcmp(p + 8, "avi", 3) != 0);
    return n >= PICTURE_START && is_jxl(p) && !jxl_available() ? jxl_missing : NULL;
}

GBytes *picture_decode_special(GBytes *file, int *w, int *h)
{
    gsize n;
    const guint8 *data = g_bytes_get_data(file, &n);
    return n < PICTURE_START ? NULL
           : is_jxl(data) ? jxl_decode(data, n, w, h) : heif_decode(data, n, w, h);
}
