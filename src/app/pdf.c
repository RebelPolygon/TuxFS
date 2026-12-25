/* TuxFS - PDF files, if Poppler is installed: pages, finding and selecting text.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The library is only loaded when a PDF is opened, so that TuxFS does not depend
 * on it. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "play.h"

#define MAX_FILE    (1 << 30)
#define MOST_HITS   10000       /* of a search */

typedef struct _PopplerDocument PopplerDocument;    /* GObjects */
typedef struct _PopplerPage PopplerPage;
typedef struct {                /* in points; the library may have more after these */
    double x1, y1, x2, y2;
} PopplerRectangle;
#define POPPLER_ERROR_ENCRYPTED 1
enum { BY_LETTER, BY_WORD, BY_LINE };           /* PopplerSelectionStyle */

/* Cairo is there wherever this part of Poppler is. */
typedef struct _cairo cairo_t;
typedef struct _cairo_surface cairo_surface_t;
typedef struct _cairo_region cairo_region_t;
typedef struct {
    int x, y, width, height;
} cairo_rectangle_int_t;
enum { CAIRO_FORMAT_ARGB32 = 0, CAIRO_STATUS_SUCCESS = 0 };

static struct {
    cairo_surface_t *(*image_surface_create)(int, int, int);
    unsigned char *(*image_surface_get_data)(cairo_surface_t *);
    int          (*image_surface_get_stride)(cairo_surface_t *);
    int          (*surface_status)(cairo_surface_t *);
    void         (*surface_flush)(cairo_surface_t *);
    void         (*surface_destroy)(cairo_surface_t *);
    cairo_t     *(*create)(cairo_surface_t *);
    void         (*destroy)(cairo_t *);
    void         (*set_source_rgb)(cairo_t *, double, double, double);
    void         (*paint)(cairo_t *);
    void         (*scale)(cairo_t *, double, double);
    int          (*region_num_rectangles)(const cairo_region_t *);
    void         (*region_get_rectangle)(const cairo_region_t *, int, cairo_rectangle_int_t *);
    void         (*region_destroy)(cairo_region_t *);
} cairo;

static struct {
    PopplerDocument *(*document_new_from_bytes)(GBytes *, const char *, GError **);
    PopplerDocument *(*document_new_from_file)(const char *, const char *, GError **);
    int          (*document_get_n_pages)(PopplerDocument *);
    PopplerPage *(*document_get_page)(PopplerDocument *, int);
    void         (*page_get_size)(PopplerPage *, double *, double *);
    void         (*page_render)(PopplerPage *, cairo_t *);
    GQuark       (*error_quark)(void);
    /* Counted from the bottom of the page, unlike the rest. */
    GList       *(*page_find_text)(PopplerPage *, const char *);
    void         (*rectangle_free)(PopplerRectangle *);
    cairo_region_t *(*page_get_selected_region)(PopplerPage *, double, int,
                                                PopplerRectangle *);
    char        *(*page_get_selected_text)(PopplerPage *, int, PopplerRectangle *);
} poppler;

static gpointer load_poppler(gpointer unused)
{
#define P(name) {"poppler_" #name, (gpointer *)&poppler.name}
#define C(name) {"cairo_" #name, (gpointer *)&cairo.name}
    static const struct {
        const char *name;
        gpointer   *to;
    } symbols[] = {
        P(document_new_from_bytes), P(document_new_from_file), P(document_get_n_pages),
        P(document_get_page), P(page_get_size), P(page_render), P(error_quark),
        P(page_find_text), P(rectangle_free), P(page_get_selected_region),
        P(page_get_selected_text),
        C(image_surface_create), C(image_surface_get_data), C(image_surface_get_stride),
        C(surface_status), C(surface_flush), C(surface_destroy), C(create), C(destroy),
        C(set_source_rgb), C(paint), C(scale), C(region_num_rectangles),
        C(region_get_rectangle), C(region_destroy)};
#undef P
#undef C
    static const char missing[] =
        "Showing PDF files needs the library Poppler. Its package is called "
        "libpoppler-glib8 or poppler-glib.";
    void *lib = dlopen("libpoppler-glib.so.8", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        lib = dlopen("libpoppler-glib.so", RTLD_NOW | RTLD_LOCAL);
    /* Looks into what the library itself needs, too. */
    for (guint i = 0; lib && i < G_N_ELEMENTS(symbols); i++)
        if (!(*symbols[i].to = dlsym(lib, symbols[i].name)))
            return (gpointer)missing;
    return lib ? NULL : (gpointer)missing;
}

const char *pdf_unavailable(void)
{
    static GOnce once = G_ONCE_INIT;
    return g_once(&once, load_poppler, NULL);
}

/* ======================================================================== */
/* The document, shared with the thread that works on it                     */
/* ======================================================================== */

typedef struct {
    gint             refs;
    PopplerDocument *doc;           /* only touched by one thread at a time */
    int              n;
    double          *w, *h;         /* of the pages */
    gint             search, choice;    /* numbers of the current ones; for work on others
                                         * it is too late */
} Doc;

struct Pdf {
    int          refs;              /* the owner, and all work on its way */
    gint         closed;
    Vault       *vault;
    char        *path;
    PdfFuncs     funcs;
    gpointer     data;
    GBytes      *file;
    GThreadPool *pool;              /* one thread, as Poppler demands */
    Doc         *doc;
    double      *scale;             /* what each page is wanted at; 0: not at all */
    GArray     **hits;              /* per page: of PdfBox, or NULL */
    int          n_hits, hit_page, hit;     /* hit_page: the one that is meant, or -1 */
    int          searched;          /* pages, of the current search */
    char        *looked_for;        /* or NULL */
    PdfSpot      from, to;          /* the selected text; from.page is -1 without */
    PdfStyle     style;
    int         *marked_for;        /* per page: the selection that its marks are of */
};

static Doc *doc_ref(Doc *d)
{
    g_atomic_int_inc(&d->refs);
    return d;
}

static void doc_unref(Doc *d)
{
    if (!g_atomic_int_dec_and_test(&d->refs))
        return;
    g_object_unref(d->doc);
    g_free(d->w);
    g_free(d->h);
    g_free(d);
}

static void pdf_unref(Pdf *p)
{
    if (--p->refs)
        return;
    /* Nothing is queued any more: each piece of work has a reference. */
    g_thread_pool_free(p->pool, FALSE, FALSE);
    for (int i = 0; p->doc && i < p->doc->n; i++)
        g_clear_pointer(&p->hits[i], g_array_unref);
    g_clear_pointer(&p->doc, doc_unref);
    g_clear_pointer(&p->file, g_bytes_unref);
    vault_unref(p->vault);
    g_free(p->path);
    g_free(p->scale);
    g_free(p->hits);
    g_free(p->marked_for);
    g_free(p->looked_for);
    g_free(p);
}

/* All that is done by the thread begins with this. */
typedef struct {
    void (*work)(gpointer job);
    Pdf  *p;                        /* a reference */
    Doc  *doc;                      /* another one */
} Head;

static void do_work(gpointer job, gpointer unused)
{
    ((Head *)job)->work(job);
}

static void job_start(Pdf *p, Head *h, void (*work)(gpointer job))
{
    h->work = work;
    h->p = p;
    p->refs++;
    h->doc = doc_ref(p->doc);
    g_thread_pool_push(p->pool, h, NULL);
}

static void job_end(gpointer job)
{
    Head *h = job;
    doc_unref(h->doc);
    pdf_unref(h->p);
    g_free(h);
}

int pdf_pages(Pdf *p)
{
    return p->doc ? p->doc->n : 0;
}

void pdf_size(Pdf *p, int page, double *w, double *h)
{
    *w = p->doc->w[page];
    *h = p->doc->h[page];
}

/* ======================================================================== */
/* Drawing                                                                   */
/* ======================================================================== */

typedef struct {
    Head    head;
    int     page;
    double  scale;
    int     w, h, stride;
    GBytes *pixels;
} Draw;

static gboolean drawn(gpointer data)
{
    Draw *d = data;
    Pdf *p = d->head.p;
    if (!p->closed && d->pixels && p->scale[d->page] == d->scale)
        p->funcs.drawn(d->page, d->scale, d->pixels, d->w, d->h, d->stride, p->data);
    g_clear_pointer(&d->pixels, g_bytes_unref);
    job_end(d);
    return G_SOURCE_REMOVE;
}

static void draw_work(gpointer data)
{
    Draw *d = data;
    Doc *doc = d->head.doc;
    /* Scrolled past already, or zoomed again? Only a hint, hence no lock. */
    if (!g_atomic_int_get(&d->head.p->closed) && d->head.p->scale[d->page] == d->scale) {
        PopplerPage *page = poppler.document_get_page(doc->doc, d->page);
        cairo_surface_t *s = cairo.image_surface_create(CAIRO_FORMAT_ARGB32, d->w, d->h);
        if (page && cairo.surface_status(s) == CAIRO_STATUS_SUCCESS) {
            cairo_t *cr = cairo.create(s);
            cairo.set_source_rgb(cr, 1, 1, 1);
            cairo.paint(cr);
            cairo.scale(cr, d->w / doc->w[d->page], d->h / doc->h[d->page]);
            poppler.page_render(page, cr);
            cairo.destroy(cr);
            cairo.surface_flush(s);
            d->stride = cairo.image_surface_get_stride(s);
            d->pixels = g_bytes_new_with_free_func(
                cairo.image_surface_get_data(s), (gsize)d->stride * (gsize)d->h,
                (GDestroyNotify)cairo.surface_destroy, s);
        } else {
            cairo.surface_destroy(s);
        }
        g_clear_object(&page);
    }
    g_idle_add(drawn, d);
}

void pdf_draw(Pdf *p, int page, double scale)
{
    if (!p->doc || p->scale[page] == scale)
        return;
    p->scale[page] = scale;
    Draw *d = g_new0(Draw, 1);
    d->page = page;
    d->scale = scale;
    d->w = MAX(1, (int)round(p->doc->w[page] * scale));
    d->h = MAX(1, (int)round(p->doc->h[page] * scale));
    job_start(p, &d->head, draw_work);
}

void pdf_forget(Pdf *p, int page)
{
    if (p->doc)
        p->scale[page] = 0;
}

/* ======================================================================== */
/* Finding text                                                              */
/* ======================================================================== */

typedef struct {
    int     page;
    GArray *hits;
} PageHits;

typedef struct {
    Head    head;
    char   *text;
    int     number;                 /* see Doc.search */
    int     first, done;            /* pages: where it began, how many since */
    GArray *some;                   /* PageHits, since the last report */
} Find;

static void find_free(Find *f)
{
    for (guint i = 0; i < f->some->len; i++) {
        GArray *hits = g_array_index(f->some, PageHits, i).hits;
        if (hits)
            g_array_unref(hits);
    }
    g_array_unref(f->some);
    g_free(f->text);
    job_end(f);
}

bool pdf_hit(Pdf *p, int *page, int *index, PdfBox *box)
{
    if (p->hit_page < 0)
        return false;
    *page = p->hit_page;
    *index = p->hit;
    *box = g_array_index(p->hits[p->hit_page], PdfBox, p->hit);
    return true;
}

char *pdf_find_status(Pdf *p)
{
    if (!p->looked_for || !p->doc)
        return g_strdup("");
    bool ready = p->searched >= p->doc->n || p->n_hits >= MOST_HITS;
    if (!p->n_hits)
        return g_strdup(ready ? "Not found" : "Searching…");
    int at = p->hit + 1;
    for (int i = 0; i < p->hit_page; i++)
        at += p->hits[i] ? (int)p->hits[i]->len : 0;
    return g_strdup_printf("%d of %d%s", at, p->n_hits,
                           !ready ? "…" : p->n_hits >= MOST_HITS ? "+" : "");
}

static gboolean find_some(gpointer data)
{
    Find *f = data;
    Pdf *p = f->head.p;
    if (p->closed || f->number != g_atomic_int_get(&p->doc->search)) {
        find_free(f);
        return G_SOURCE_REMOVE;
    }
    for (guint i = 0; i < f->some->len; i++) {
        PageHits *h = &g_array_index(f->some, PageHits, i);
        GArray *hits = g_steal_pointer(&h->hits);
        if (p->hits[h->page])
            g_array_unref(p->hits[h->page]);
        p->hits[h->page] = hits;
        p->n_hits += (int)hits->len;
        p->funcs.found(h->page, g_array_ref(hits), p->data);
        if (p->hit_page < 0 && hits->len) {
            p->hit_page = h->page;
            p->hit = 0;
        }
    }
    g_array_set_size(f->some, 0);
    p->searched = f->done;
    p->funcs.hit(p->data);
    if (f->done < p->doc->n && p->n_hits < MOST_HITS)
        g_thread_pool_push(p->pool, f, NULL);   /* after pages waiting to be drawn */
    else
        find_free(f);
    return G_SOURCE_REMOVE;
}

static void find_work(gpointer data)
{
    Find *f = data;
    Doc *doc = f->head.doc;
    gint64 until = g_get_monotonic_time() + 40000;
    while (f->done < doc->n && g_get_monotonic_time() < until &&
           f->number == g_atomic_int_get(&doc->search)) {
        int i = (f->first + f->done++) % doc->n;
        PopplerPage *page = poppler.document_get_page(doc->doc, i);
        GList *all = page ? poppler.page_find_text(page, f->text) : NULL;
        PageHits h = {i, all ? g_array_new(FALSE, FALSE, sizeof(PdfBox)) : NULL};
        for (GList *l = all; l; l = l->next) {
            const PopplerRectangle *r = l->data;
            PdfBox box = {(float)r->x1, (float)(doc->h[i] - r->y2), (float)(r->x2 - r->x1),
                          (float)(r->y2 - r->y1)};
            g_array_append_val(h.hits, box);
        }
        g_list_free_full(all, (GDestroyNotify)poppler.rectangle_free);
        g_clear_object(&page);
        if (h.hits)
            g_array_append_val(f->some, h);
    }
    g_idle_add(find_some, f);
}

void pdf_find(Pdf *p, const char *text, int first)
{
    if (!p->doc)
        return;
    g_atomic_int_inc(&p->doc->search);
    p->n_hits = p->searched = 0;
    p->hit_page = -1;
    for (int i = 0; i < p->doc->n; i++)
        if (p->hits[i]) {
            g_clear_pointer(&p->hits[i], g_array_unref);
            p->funcs.found(i, NULL, p->data);
        }
    char *copy = text && *text ? g_strdup(text) : NULL;
    g_free(p->looked_for);
    p->looked_for = copy;
    if (!copy)
        return;
    Find *f = g_new0(Find, 1);
    f->text = g_strdup(copy);
    f->number = g_atomic_int_get(&p->doc->search);
    f->first = CLAMP(first, 0, p->doc->n - 1);
    f->some = g_array_new(FALSE, FALSE, sizeof(PageHits));
    job_start(p, &f->head, find_work);
}

void pdf_find_step(Pdf *p, int step)
{
    if (!p->doc || !p->n_hits)
        return;
    int page = p->hit_page, hit = p->hit + step;
    while (!p->hits[page] || hit < 0 || hit >= (int)p->hits[page]->len) {
        page = (page + step + p->doc->n) % p->doc->n;
        const GArray *hits = p->hits[page];
        hit = step > 0 || !hits ? 0 : (int)hits->len - 1;
        if (hits && hits->len)
            break;
    }
    p->hit_page = page;
    p->hit = hit;
    p->funcs.hit(p->data);
}

/* ======================================================================== */
/* Selecting and copying text                                                */
/* ======================================================================== */

typedef struct {
    Head             head;
    int              number;        /* see Doc.choice */
    int              page;
    PdfStyle         style;
    PopplerRectangle part;
    GArray          *marks;
} Mark;

/* What of a page lies between two spots. */
static PopplerRectangle part_of_page(const Doc *d, const PdfSpot *a, const PdfSpot *b,
                                     int page)
{
    if (a->page > b->page) {
        const PdfSpot *t = a;
        a = b;
        b = t;
    }
    return (PopplerRectangle){page == a->page ? a->x : 0, page == a->page ? a->y : 0,
                              page == b->page ? b->x : d->w[page],
                              page == b->page ? b->y : d->h[page]};
}

static gboolean marked(gpointer data)
{
    Mark *m = data;
    Pdf *p = m->head.p;
    if (!p->closed && m->marks && m->number == g_atomic_int_get(&p->doc->choice))
        p->funcs.marked(m->page, g_steal_pointer(&m->marks), p->data);
    g_clear_pointer(&m->marks, g_array_unref);
    job_end(m);
    return G_SOURCE_REMOVE;
}

static void mark_work(gpointer data)
{
    Mark *m = data;
    const float fine = 4;           /* regions are made of whole numbers */
    if (m->number == g_atomic_int_get(&m->head.doc->choice)) {
        PopplerPage *page = poppler.document_get_page(m->head.doc->doc, m->page);
        cairo_region_t *r = page ? poppler.page_get_selected_region(page, fine, (int)m->style,
                                                                    &m->part) : NULL;
        m->marks = g_array_new(FALSE, FALSE, sizeof(PdfBox));
        for (int i = 0; r && i < cairo.region_num_rectangles(r); i++) {
            cairo_rectangle_int_t q;
            cairo.region_get_rectangle(r, i, &q);
            PdfBox box = {(float)q.x / fine, (float)q.y / fine, (float)q.width / fine,
                          (float)q.height / fine};
            g_array_append_val(m->marks, box);
        }
        if (r)
            cairo.region_destroy(r);
        g_clear_object(&page);
    }
    g_idle_add(marked, m);
}

void pdf_marks(Pdf *p, int first, int last)
{
    if (!p->doc || p->from.page < 0)
        return;
    int number = g_atomic_int_get(&p->doc->choice);
    first = MAX(first, MIN(p->from.page, p->to.page));
    last = MIN(last, MAX(p->from.page, p->to.page));
    for (int i = first; i <= last; i++) {
        if (p->marked_for[i] == number)
            continue;
        p->marked_for[i] = number;
        Mark *m = g_new0(Mark, 1);
        m->number = number;
        m->page = i;
        m->style = p->style;
        m->part = part_of_page(p->doc, &p->from, &p->to, i);
        job_start(p, &m->head, mark_work);
    }
}

void pdf_select(Pdf *p, PdfSpot from, PdfSpot to, PdfStyle style, int first, int last)
{
    if (!p->doc)
        return;
    const int lo = MIN(p->from.page, p->to.page), hi = MAX(p->from.page, p->to.page);
    const bool was = p->from.page >= 0;
    p->from = from;
    p->to = to;
    p->style = style;
    g_atomic_int_inc(&p->doc->choice);
    for (int i = lo; was && i <= hi; i++)
        if (p->marked_for[i] && (from.page < 0 || i < MIN(from.page, to.page) ||
                                 i > MAX(from.page, to.page))) {
            p->marked_for[i] = 0;
            p->funcs.marked(i, NULL, p->data);
        }
    pdf_marks(p, first, last);
}

typedef struct {
    Head     head;
    PdfSpot  from, to;
    PdfStyle style;
    char    *text;
} Copy;

static gboolean copied(gpointer data)
{
    Copy *c = data;
    if (!c->head.p->closed && *c->text)
        c->head.p->funcs.copied(c->text, c->head.p->data);
    g_free(c->text);
    job_end(c);
    return G_SOURCE_REMOVE;
}

static void copy_work(gpointer data)
{
    Copy *c = data;
    Doc *doc = c->head.doc;
    GString *s = g_string_new(NULL);
    int lo = MIN(c->from.page, c->to.page), hi = MAX(c->from.page, c->to.page);
    for (int i = lo; i <= hi && !g_atomic_int_get(&c->head.p->closed); i++) {
        PopplerRectangle part = part_of_page(doc, &c->from, &c->to, i);
        PopplerPage *page = poppler.document_get_page(doc->doc, i);
        g_autofree char *text =
            page ? poppler.page_get_selected_text(page, (int)c->style, &part) : NULL;
        if (text)
            g_string_append_printf(s, "%s%s", s->len ? "\n" : "", text);
        g_clear_object(&page);
    }
    c->text = g_string_free(s, FALSE);
    g_idle_add(copied, c);
}

void pdf_copy(Pdf *p)
{
    if (!p->doc || p->from.page < 0)
        return;
    Copy *c = g_new0(Copy, 1);
    c->from = p->from;
    c->to = p->to;
    c->style = p->style;
    job_start(p, &c->head, copy_work);
}

/* ======================================================================== */
/* Opening                                                                   */
/* ======================================================================== */

typedef struct {
    Pdf    *p;                      /* a reference */
    char   *password;
    GBytes *file;
    Doc    *doc;
    GError *error;
} Load;

/* If a password is wrong, Poppler crashes, since it tries once more with data that it has
 * freed already. Only documents that it opens by their name are safe from that, in all
 * versions so far. So it gets one that has a name, but only exists in memory. */
static PopplerDocument *open_with_password(GBytes *file, const char *password, GError **error)
{
    gsize n, at = 0;
    const char *data = g_bytes_get_data(file, &n);
    PopplerDocument *doc = NULL;
    int fd = memfd_create("pdf", MFD_CLOEXEC);
    ssize_t r = fd < 0 ? -1 : 0;
    while (r >= 0 && at < n && (r = write(fd, data + at, n - at)) >= 0)
        at += (gsize)r;
    if (r < 0) {
        g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(errno), g_strerror(errno));
    } else {
        g_autofree char *name = g_strdup_printf("file:///proc/self/fd/%d", fd);
        doc = poppler.document_new_from_file(name, password, error);
    }
    if (fd >= 0)
        close(fd);
    return doc;
}

static void load_work(gpointer data)
{
    Load *l = data;
    if (!l->file) {
        int r = vault_load(l->p->vault, l->p->path, MAX_FILE, &l->file);
        if (r) {
            g_set_error_literal(&l->error, G_IO_ERROR, g_io_error_from_errno(-r),
                                r == -EFBIG ? "The file is too large"
                                            : error_advice(r));
            return;
        }
    }
    PopplerDocument *doc =
        l->password ? open_with_password(l->file, l->password, &l->error)
                    : poppler.document_new_from_bytes(l->file, NULL, &l->error);
    if (!doc)
        return;
    Doc *d = g_new0(Doc, 1);
    d->refs = 1;
    d->doc = doc;
    d->n = poppler.document_get_n_pages(doc);
    d->w = g_new0(double, d->n);
    d->h = g_new0(double, d->n);
    for (int i = 0; i < d->n; i++) {
        PopplerPage *page = poppler.document_get_page(doc, i);
        if (page)
            poppler.page_get_size(page, &d->w[i], &d->h[i]);
        g_clear_object(&page);
        if (d->w[i] <= 0 || d->h[i] <= 0)
            d->w[i] = 595, d->h[i] = 842;
    }
    l->doc = d;
}

static void take_document(Pdf *p, Load *l)
{
    if (!p->file && l->file)
        p->file = g_bytes_ref(l->file);
    bool locked = l->error && l->error->domain == poppler.error_quark() &&
                  l->error->code == POPPLER_ERROR_ENCRYPTED;
    if (l->error || !l->doc->n) {
        p->funcs.opened(locked && l->password ? "That was not the right password."
                        : locked ? NULL : l->error ? l->error->message
                                                   : "It has no pages.", locked, p->data);
        return;
    }
    p->doc = doc_ref(l->doc);
    p->scale = g_new0(double, p->doc->n);
    p->hits = g_new0(GArray *, p->doc->n);
    p->marked_for = g_new0(int, p->doc->n);
    p->funcs.opened(NULL, false, p->data);
}

static void load_done(gpointer data)
{
    Load *l = data;
    if (!l->p->closed && !l->p->doc)
        take_document(l->p, l);
    pdf_unref(l->p);
    g_free(l->password);
    g_clear_pointer(&l->file, g_bytes_unref);
    g_clear_pointer(&l->doc, doc_unref);
    g_clear_error(&l->error);
    g_free(l);
}

void pdf_open(Pdf *p, const char *password)
{
    Load *l = g_new0(Load, 1);
    l->p = p;
    p->refs++;
    l->password = g_strdup(password);
    l->file = p->file ? g_bytes_ref(p->file) : NULL;
    run_async(load_work, load_done, l);
}

Pdf *pdf_new(Vault *v, const char *path, const PdfFuncs *funcs, gpointer data)
{
    Pdf *p = g_new0(Pdf, 1);
    p->refs = 1;
    p->vault = vault_ref(v);
    p->path = g_strdup(path);
    p->funcs = *funcs;
    p->data = data;
    p->hit_page = p->from.page = p->to.page = -1;
    p->pool = g_thread_pool_new(do_work, NULL, 1, FALSE, NULL);
    return p;
}

void pdf_free(Pdf *p)
{
    g_atomic_int_set(&p->closed, 1);
    if (p->doc) {                   /* nobody waits for these any more */
        g_atomic_int_inc(&p->doc->search);
        g_atomic_int_inc(&p->doc->choice);
    }
    pdf_unref(p);
}
