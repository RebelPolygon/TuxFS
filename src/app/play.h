/* TuxFS - films, music and PDF files from a vault, for front ends that draw them.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef TUXFS_PLAY_H
#define TUXFS_PLAY_H

#include "app.h"

G_BEGIN_DECLS

/* ======================================================================== */
/* player.c - with GStreamer, if it is installed                             */
/* ======================================================================== */

/* What has to be installed, or NULL if everything is there. Can take a moment. */
const char *player_unavailable(void);

/* Times are in nanoseconds. */
#define SECOND G_GINT64_CONSTANT(1000000000)

typedef struct Player Player;

typedef struct {
    guint       index;              /* of the file in the list */
    bool        plays;              /* or will as soon as it can */
    bool        waits;              /* for the first picture */
    const char *problem;            /* why there is nothing to see or hear, or NULL */
    gint64      at, length;         /* length 0: not known */
    const char *words;              /* subtitles to be shown now, or "" */
    const char *title, *artist, *album;     /* of music; NULL: not known */
} PlayerState;

typedef struct {
    void (*changed)(gpointer data);     /* anything in the state */
    void (*loaded)(gpointer data);      /* another file, or the first one */
    /* 32-bit pixels: blue, green, red, nothing. NULL: there is none at the moment. */
    void (*picture)(GBytes *pixels, int width, int height, gpointer data);
    void (*cover)(GBytes *image, gpointer data);    /* a file, of a piece of music */
} PlayerFuncs;

/* Plays the files of a list, beginning with number index. paths: of char *, taken over */
Player *player_new(Vault *v, GPtrArray *paths, guint index, bool video,
                   const PlayerFuncs *funcs, gpointer data);
void    player_free(Player *p);         /* none of the functions are called any more */
const PlayerState *player_state(Player *p);
guint   player_count(Player *p);
const char *player_path(Player *p);
void    player_play(Player *p, bool on);
void    player_seek(Player *p, gint64 to);      /* often, as when a slider is moved */
void    player_skip(Player *p, gint64 by);
/* Another file. Going back leads to the start of this one first, like in every player. */
void    player_next(Player *p, int step);
void    player_volume_changed(Player *p);       /* settings.volume */

/* Something to choose from. what: "speed", "audio" or "text" */
typedef struct {
    char *id, *label;
    bool  chosen;
} PlayerChoice;
GPtrArray *player_choices(Player *p, const char *what);     /* of PlayerChoice; maybe empty */
void       player_choose(Player *p, const char *what, const char *id);

/* A picture from somewhere in a film, or of a kind that nothing else can decode, such as HEIC
 * or JPEG XL: red, green, blue, alpha. For use in threads. NULL if there is none. */
GBytes *player_still(Vault *v, const char *path, int *width, int *height);

char   *format_clock(gint64 at, gint64 length);     /* "1:02 / 3:45" */

/* pictures.c. Whether this is a JPEG file of which a small picture takes little memory, however
 * large it says it is. Others need memory for each of their pixels, up to 8 bytes. */
bool    jpeg_scales(GBytes *file);

/* For player_still(). Whether it is such a kind, by the first bytes of the file. */
#define PICTURE_START   12
bool    picture_is_special(const guint8 *start, gsize n);
/* What has to be installed to see all of these kinds, or this picture. NULL if nothing. */
const char *pictures_unavailable(void);
const char *picture_problem(GBytes *file);
GBytes *picture_decode_special(GBytes *file, int *width, int *height);

/* A JPEG file as JPEG XL and back, without any loss. The first one only succeeds if exactly
 * the same file can be made of it again, which it tries. For use in threads. */
bool    jxl_available(void);        /* whether the library is installed */
GBytes *jxl_from_jpeg(GBytes *file, GError **error);
GBytes *jxl_to_jpeg(GBytes *file, GError **error);
/* Whether that will work, by looking at how the file is made. If not whole, that is quick for
 * each JPEG file: then it is not checked if it is complete, and what is behind the picture. */
typedef enum { WILL_NOT_WORK, WILL_WORK, NEEDS_NEWER /* version of libjxl */ } Outlook;
Outlook jpeg_fits_jxl(VaultFile *f, bool whole);
Outlook jxl_has_jpeg(VaultFile *f);

/* ======================================================================== */
/* pdf.c - with Poppler, if it is installed                                  */
/* ======================================================================== */

const char *pdf_unavailable(void);

typedef struct Pdf Pdf;             /* its work is done by a thread of its own */

/* All measures are in points (1/72 inch), from the top left of the page. */
typedef struct {
    float x, y, width, height;
} PdfBox;

typedef struct {
    int    page;
    double x, y;
} PdfSpot;

typedef enum { PDF_LETTERS, PDF_WORDS, PDF_LINES } PdfStyle;

typedef struct {
    /* It is open. Else problem tells why not, or it needs a password. */
    void (*opened)(const char *problem, bool wants_password, gpointer data);
    /* Pixels as Cairo has them (ARGB32 as native-endian numbers). */
    void (*drawn)(int page, double scale, GBytes *pixels, int width, int height, int stride,
                  gpointer data);
    /* Places where the text looked for was found, or marks of the selected text; of PdfBox,
     * to be kept or freed. NULL: none any more */
    void (*found)(int page, GArray *boxes, gpointer data);
    void (*marked)(int page, GArray *boxes, gpointer data);
    /* The place that is meant now, or more of the document was searched. */
    void (*hit)(gpointer data);
    void (*copied)(const char *text, gpointer data);
} PdfFuncs;

Pdf  *pdf_new(Vault *v, const char *path, const PdfFuncs *funcs, gpointer data);
void  pdf_free(Pdf *p);             /* none of the functions are called any more */
void  pdf_open(Pdf *p, const char *password);   /* NULL at first */
int   pdf_pages(Pdf *p);
void  pdf_size(Pdf *p, int page, double *width, double *height);
/* scale: pixels per point. Calls drawn() for it, unless pdf_forget() comes before. If the
 * page is wanted at another scale later, only that counts. */
void  pdf_draw(Pdf *p, int page, double scale);
void  pdf_forget(Pdf *p, int page);

/* Finding text. first: the page to begin with. An empty text ends it. */
void  pdf_find(Pdf *p, const char *text, int first);
void  pdf_find_step(Pdf *p, int step);          /* 1 or -1 */
/* The place that is meant now; false if there is none. */
bool  pdf_hit(Pdf *p, int *page, int *index, PdfBox *box);
char *pdf_find_status(Pdf *p);                  /* "3 of 12", "Not found" */

/* Selecting text; from.page -1: nothing. The pages first to last can be seen: only for these
 * marked() is called now, for others when pdf_marks() is called. */
void  pdf_select(Pdf *p, PdfSpot from, PdfSpot to, PdfStyle style, int first, int last);
void  pdf_marks(Pdf *p, int first, int last);
void  pdf_copy(Pdf *p);

G_END_DECLS

#endif
