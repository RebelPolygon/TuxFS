/* TuxFS - keeping a picture turned, without any loss.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * JPEG files say how they want to be turned, so only that is changed. PNG files are made
 * anew, with all notes they contain. */
#include <string.h>

#include "files.h"
#include "front.h"

#define MAX_FILE    (512 << 20)

static guint get16(const guchar *p, bool le)
{
    return le ? p[0] | (guint)p[1] << 8 : (guint)p[0] << 8 | p[1];
}

static guint get32(const guchar *p, bool le)
{
    return le ? get16(p, le) | get16(p + 2, le) << 16
              : get16(p, le) << 16 | get16(p + 2, le);
}

static void put16(guchar *p, guint v, bool le)
{
    p[le ? 0 : 1] = v & 255;
    p[le ? 1 : 0] = v >> 8 & 255;
}

static void put32(guchar *p, guint v, bool le)
{
    put16(p + (le ? 0 : 2), v & 0xffff, le);
    put16(p + (le ? 2 : 0), v >> 16, le);
}

/* The EXIF orientation after turning the picture by 90 degrees to the right. */
static guint turned(guint o)
{
    static const guint next[] = {0, 6, 7, 8, 5, 2, 3, 4, 1};
    return next[o >= 1 && o <= 8 ? o : 1];
}

/* Finds the TIFF block in a JPEG file's EXIF segment. */
static bool find_exif(const guchar *p, gsize n, gsize *segment, gsize *tiff,
                      gsize *end, gsize *insert)
{
    gsize at = 2;
    *insert = 2;
    while (at + 4 <= n && p[at] == 0xff) {
        guint marker = p[at + 1], len = get16(p + at + 2, false);
        if (marker == 0xff) {       /* padding */
            at++;
            continue;
        }
        if (marker == 0xda || marker == 0xd9 || len < 2 || at + 2 + len > n)
            break;
        if (marker == 0xe0)
            *insert = at + 2 + len; /* after the JFIF header */
        if (marker == 0xe1 && len >= 2 + 6 + 8 &&
            !memcmp(p + at + 4, "Exif\0\0", 6)) {
            *segment = at;
            *tiff = at + 10;
            *end = at + 2 + len;
            return true;
        }
        at += 2 + len;
    }
    return false;
}

/* Changes nothing but the orientation, so that nothing is compressed anew and
 * no metadata gets lost. NULL if the file is not made as expected. */
static GBytes *jpeg_turned(GBytes *in, int quarters)
{
    gsize n, segment, tiff, end, insert;
    const guchar *p = g_bytes_get_data(in, &n);
    if (n < 4 || p[0] != 0xff || p[1] != 0xd8)
        return NULL;
    guint o = 1;
    if (!find_exif(p, n, &segment, &tiff, &end, &insert)) {
        for (int i = 0; i < quarters; i++)
            o = turned(o);
        guchar exif[] = {0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
                         'M', 'M', 0, 42, 0, 0, 0, 8,   /* header */
                         0, 1,                          /* one entry */
                         0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, (guchar)o, 0, 0,
                         0, 0, 0, 0};                   /* no further IFD */
        GByteArray *out = g_byte_array_sized_new((guint)(n + sizeof exif));
        g_byte_array_append(out, p, (guint)insert);
        g_byte_array_append(out, exif, sizeof exif);
        g_byte_array_append(out, p + insert, (guint)(n - insert));
        return g_byte_array_free_to_bytes(out);
    }
    gsize size = end - tiff;
    bool le = p[tiff] == 'I';
    guint ifd = get32(p + tiff + 4, le);
    if (memcmp(p + tiff, le ? "II*\0" : "MM\0*", 4) || ifd < 8 || ifd + 2 > size)
        return NULL;
    guint count = get16(p + tiff + ifd, le);
    if (ifd + 2 + (gsize)count * 12 + 4 > size)
        return NULL;
    for (guint i = 0; i < count; i++) {
        gsize e = tiff + ifd + 2 + (gsize)i * 12;
        if (get16(p + e, le) != 0x0112)
            continue;
        o = get16(p + e + 8, le);
        for (int k = 0; k < quarters; k++)
            o = turned(o);
        guchar *copy = g_memdup2(p, n);
        put16(copy + e + 8, o, le);
        return g_bytes_new_take(copy, n);
    }
    /* No such entry: put a longer copy of the directory at the end, as its
     * entries point to places counted from the start of the block. */
    gsize dir = size + (size & 1), grown = dir + 2 + ((gsize)count + 1) * 12 + 4;
    if (grown + 8 > 65535)
        return NULL;
    for (int k = 0; k < quarters; k++)
        o = turned(o);
    guchar *block = g_malloc0(grown);
    memcpy(block, p + tiff, size);
    put32(block + 4, (guint)dir, le);
    put16(block + dir, count + 1, le);
    guchar *w = block + dir + 2;
    const guchar *r = p + tiff + ifd + 2;
    bool written = false;
    for (guint i = 0; i <= count; i++) {
        /* Entries are sorted by their number. */
        if (!written && (i == count || get16(r, le) > 0x0112)) {
            put16(w, 0x0112, le);
            put16(w + 2, 3, le);
            put32(w + 4, 1, le);
            put16(w + 8, o, le);
            w += 12;
            written = true;
        }
        if (i < count) {
            memcpy(w, r, 12);
            w += 12;
            r += 12;
        }
    }
    memcpy(w, r, 4);                /* the next directory */
    GByteArray *out = g_byte_array_sized_new((guint)(n + grown - size));
    guchar head[4] = {0xff, 0xe1, 0, 0};
    put16(head + 2, (guint)(grown + 8), false);
    g_byte_array_append(out, p, (guint)segment);
    g_byte_array_append(out, head, 4);
    g_byte_array_append(out, p + segment + 4, 6);
    g_byte_array_append(out, block, (guint)grown);
    g_byte_array_append(out, p + end, (guint)(n - end));
    g_free(block);
    return g_byte_array_free_to_bytes(out);
}

/* ---- PNG: has to be made anew, without losing anything --------------------------------- */

#define PNG_START   "\x89PNG\r\n\x1a\n"

/* The next chunk of a PNG file, with its length, name and checksum. */
static bool png_chunk(const guchar *p, gsize n, gsize *at, const guchar **chunk, gsize *len)
{
    if (*at + 12 > n)
        return false;
    gsize size = get32(p + *at, false);
    if (size > n - *at - 12)
        return false;
    *chunk = p + *at;
    *len = size + 12;
    *at += *len;
    return true;
}

static bool chunk_is(const guchar *chunk, const char *names)
{
    for (; *names; names += 4)
        if (!memcmp(chunk + 4, names, 4))
            return true;
    return false;
}

/* Not if it moves, or has finer colours than what the picture is decoded to. */
static bool png_can_turn(const guchar *p, gsize n)
{
    const guchar *c;
    gsize at = 8, len;
    if (n < 8 || memcmp(p, PNG_START, 8) || !png_chunk(p, n, &at, &c, &len) ||
        !chunk_is(c, "IHDR") || len < 25 || c[16] > 8)
        return false;
    while (png_chunk(p, n, &at, &c, &len) && !chunk_is(c, "IDAT"))
        if (chunk_is(c, "acTL"))
            return false;
    return true;
}

static guint32 png_crc(const guchar *p, gsize n)
{
    guint32 c = 0xffffffff;
    for (gsize i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = c & 1 ? c >> 1 ^ 0xedb88320 : c >> 1;
    }
    return ~c;
}

/* Takes over what the old file says about itself: texts, colours, the resolution. */
static GBytes *png_with_notes(const guchar *old, gsize old_len, const guchar *new,
                              gsize new_len, bool sideways)
{
    static const char keep[] = "tEXtzTXtiTXteXIftIMEpHYsgAMAcHRMsRGBcICP";
    GByteArray *out = g_byte_array_sized_new((guint)new_len);
    const guchar *c;
    gsize at = 8, len;
    g_byte_array_append(out, new, 8);
    while (png_chunk(new, new_len, &at, &c, &len)) {
        bool head = chunk_is(c, "IHDR");
        if (head || !chunk_is(c, keep))
            g_byte_array_append(out, c, (guint)len);
        gsize from = 8;
        while (head && png_chunk(old, old_len, &from, &c, &len)) {
            if (!chunk_is(c, keep))
                continue;
            guint start = out->len;
            g_byte_array_append(out, c, (guint)len);
            guchar *copy = out->data + start;
            if (chunk_is(c, "pHYs") && sideways && len == 21) {
                memcpy(copy + 8, c + 12, 4);
                memcpy(copy + 12, c + 8, 4);
                put32(copy + 17, png_crc(copy + 4, 13), false);
            }
        }
    }
    return g_byte_array_free_to_bytes(out);
}

static GBytes *png_turned(GBytes *in, int quarters, GError **error)
{
    gsize n, len;
    const guchar *p = g_bytes_get_data(in, &n), *q;
    g_autoptr(GBytes) made = front_turned_png(in, quarters, error);
    if (!made)
        return NULL;
    q = g_bytes_get_data(made, &len);
    return png_with_notes(p, n, q, len, quarters & 1);
}

bool picture_can_turn(GBytes *data)
{
    gsize n;
    const guchar *p = g_bytes_get_data(data, &n);
    return (n > 3 && p[0] == 0xff && p[1] == 0xd8) || png_can_turn(p, n);
}

bool picture_save_turned(Vault *v, const char *path, int quarters, GError **error)
{
    g_autoptr(GBytes) data = NULL, out = NULL;
    int r = vault_load(v, path, MAX_FILE, &data);
    if (!r) {
        gsize n;
        const guchar *p = g_bytes_get_data(data, &n);
        if (n > 3 && p[0] == 0xff && p[1] == 0xd8)
            out = jpeg_turned(data, quarters);
        else if (png_can_turn(p, n) && !(out = png_turned(data, quarters, error)))
            return false;
        if (!out) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                "This picture cannot be saved turned.");
            return false;
        }
        gsize len;
        const void *bytes = g_bytes_get_data(out, &len);
        r = vault_store(v, path, bytes, len);
    }
    if (r)
        g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(-r),
                            error_text(r));
    return !r;
}
