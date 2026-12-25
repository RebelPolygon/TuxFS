/* TuxFS - reading PDF files.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * app/pdf.c knows what is in them. */
#include <math.h>
#include <stdlib.h>

#include "app/play.h"
#include "ui.h"

#define MAX_PIXELS  24e6        /* per page; beyond that it gets blurred */
#define GAP         14
#define NEAR_BY     2           /* pages drawn before and after the visible */

/* ======================================================================== */
/* The widget for one page                                                   */
/* ======================================================================== */

#define TF_TYPE_PAGE (tf_page_get_type())
G_DECLARE_FINAL_TYPE(TfPage, tf_page, TF, PAGE, GtkWidget)

struct _TfPage {
    GtkWidget   parent;
    int         w, h;               /* logical pixels */
    double      point;              /* of these in a point */
    GdkTexture *texture;
    GArray     *hits;               /* of PdfBox: what was found, or NULL */
    int         hit;                /* the one to go to, or -1 */
    GArray     *chosen;             /* the same for the selected text */
};
G_DEFINE_FINAL_TYPE(TfPage, tf_page, GTK_TYPE_WIDGET)

static void page_measure(GtkWidget *w, GtkOrientation o, int for_size, int *min,
                         int *nat, int *min_base, int *nat_base)
{
    TfPage *p = TF_PAGE(w);
    *min = *nat = o == GTK_ORIENTATION_HORIZONTAL ? p->w : p->h;
}

static void draw_marks(TfPage *p, GtkSnapshot *snap, const GArray *marks, int special,
                       const GdkRGBA *color, const GdkRGBA *special_color)
{
    for (guint i = 0; marks && i < marks->len; i++) {
        const PdfBox *b = &g_array_index(marks, PdfBox, i);
        const float k = (float)p->point;
        graphene_rect_t r = GRAPHENE_RECT_INIT(b->x * k, b->y * k, b->width * k,
                                               b->height * k);
        gtk_snapshot_append_color(snap, (int)i == special ? special_color : color, &r);
    }
}

static void page_snapshot(GtkWidget *w, GtkSnapshot *snap)
{
    static const GdkRGBA found = {1, .85f, .1f, .4f}, here = {1, .45f, 0, .5f},
                         chosen = {.2f, .5f, 1, .32f};
    TfPage *p = TF_PAGE(w);
    if (p->texture)
        gtk_snapshot_append_texture(snap, p->texture,
                                    &GRAPHENE_RECT_INIT(0, 0, (float)p->w, (float)p->h));
    draw_marks(p, snap, p->hits, p->hit, &found, &here);
    draw_marks(p, snap, p->chosen, -1, &chosen, &chosen);
}

/* Takes over the marks. */
static void page_set_marks(TfPage *p, GArray **place, GArray *marks)
{
    if (*place)
        g_array_unref(*place);
    *place = marks;
    gtk_widget_queue_draw(GTK_WIDGET(p));
}

static void tf_page_dispose(GObject *o)
{
    TfPage *p = TF_PAGE(o);
    g_clear_object(&p->texture);
    g_clear_pointer(&p->hits, g_array_unref);
    g_clear_pointer(&p->chosen, g_array_unref);
    G_OBJECT_CLASS(tf_page_parent_class)->dispose(o);
}

static void tf_page_class_init(TfPageClass *c)
{
    G_OBJECT_CLASS(c)->dispose = tf_page_dispose;
    GTK_WIDGET_CLASS(c)->measure = page_measure;
    GTK_WIDGET_CLASS(c)->snapshot = page_snapshot;
}

static void tf_page_init(TfPage *p)
{
    p->point = 1;
    p->hit = -1;
    gtk_widget_add_css_class(GTK_WIDGET(p), "pdf-page");
    gtk_widget_set_halign(GTK_WIDGET(p), GTK_ALIGN_CENTER);
}

typedef struct {
    Viewer      base;
    Pdf        *pdf;                /* NULL once stopped */
    int         n;                  /* pages, 0 until it is open */
    GtkWidget  *title, *entry, *count, *percent, *spinner, *scroll, *pages, *page_box;
    GtkAdjustment *vadj;
    TfPage    **page;
    double     *top;                /* of the pages; one more for the end */
    double      zoom;               /* 1 = 96 dpi */
    bool        fit;                /* to the width */
    int         width;              /* last seen */
    int         keep_page;          /* to be shown again after zooming, or -1 */
    double      keep_part;
    bool        zoomed;
    int         shown;              /* page number in the entry */
    GtkEventController *wheel;
    FindBar    *findbar;
    int         hit_page;           /* the one with TfPage.hit, or -1 */
    PdfSpot     from, to;           /* the selected text; from.page is -1 without */
    PdfStyle    style;
    guint       pull_timer;         /* selecting beyond the edge of the window */
    double      pull_x, pull_y;     /* where the pointer is then, in v->scroll */
} PdfViewer;

/* ======================================================================== */
/* Layout                                                                    */
/* ======================================================================== */

static int page_at(PdfViewer *v, double y)
{
    int lo = 0, hi = v->n - 1;
    while (lo < hi) {               /* the last one that starts above y */
        int mid = (lo + hi + 1) / 2;
        if (v->top[mid] <= y)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

static void update_visible(PdfViewer *v)
{
    if (!v->n || v->keep_page >= 0)
        return;
    double y = gtk_adjustment_get_value(v->vadj);
    double height = gtk_adjustment_get_page_size(v->vadj);
    int first = page_at(v, y), last = page_at(v, y + height);
    int now = page_at(v, y + height / 3);
    double device = gtk_widget_get_scale_factor(v->base.page);
    for (int i = 0; i < v->n; i++) {
        TfPage *p = v->page[i];
        if (i < first - NEAR_BY || i > last + NEAR_BY) {
            g_clear_object(&p->texture);
            pdf_forget(v->pdf, i);
            continue;
        }
        double scale = v->zoom * 96 / 72 * device;
        double pixels = (double)p->w * p->h * device * device;
        if (pixels > MAX_PIXELS)
            scale *= sqrt(MAX_PIXELS / pixels);
        pdf_draw(v->pdf, i, scale);
    }
    pdf_marks(v->pdf, first, last);
    if (now != v->shown && !gtk_widget_has_focus(v->entry)) {
        g_autofree char *text = g_strdup_printf("%d", now + 1);
        v->shown = now;
        gtk_editable_set_text(GTK_EDITABLE(v->entry), text);
    }
}

static void layout(PdfViewer *v)
{
    double y = GAP, w, h;
    if (!v->n)
        return;
    if (v->fit) {
        double widest = 0;
        for (int i = 0; i < v->n; i++) {
            pdf_size(v->pdf, i, &w, &h);
            widest = MAX(widest, w * 96 / 72);
        }
        v->zoom = CLAMP((v->width - 2 * GAP) / widest, 0.1, 1.6);
    }
    for (int i = 0; i < v->n; i++) {
        TfPage *p = v->page[i];
        pdf_size(v->pdf, i, &w, &h);
        p->w = MAX(1, (int)round(w * 96 / 72 * v->zoom));
        p->h = MAX(1, (int)round(h * 96 / 72 * v->zoom));
        p->point = p->w / w;
        v->top[i] = y;
        y += p->h + GAP;
        gtk_widget_queue_resize(GTK_WIDGET(p));
    }
    v->top[v->n] = y;
    g_autofree char *text = g_strdup_printf("%.0f %%", v->zoom * 100);
    gtk_label_set_text(GTK_LABEL(v->percent), text);
}

/* Remembers what is in the middle of the window while everything moves. */
static void relayout(PdfViewer *v)
{
    double top = gtk_adjustment_get_value(v->vadj);
    if (v->n && v->keep_page < 0 && top > 0) {    /* at the start, stay there */
        double y = top + gtk_adjustment_get_page_size(v->vadj) / 2;
        int i = page_at(v, y);
        v->keep_page = i;
        v->keep_part = (y - v->top[i]) / MAX(1, v->page[i]->h);
    }
    layout(v);
}

static gboolean restore_place(gpointer data)
{
    PdfViewer *v = data;
    if (v->keep_page >= 0) {
        double y = v->top[v->keep_page] + v->keep_part * v->page[v->keep_page]->h;
        v->keep_page = -1;
        gtk_adjustment_set_value(v->vadj,
                                 y - gtk_adjustment_get_page_size(v->vadj) / 2);
    }
    if (v->zoomed) {                /* show the middle of wide pages */
        GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(
            GTK_SCROLLED_WINDOW(v->scroll));
        v->zoomed = false;
        gtk_adjustment_set_value(h, (gtk_adjustment_get_upper(h) -
                                     gtk_adjustment_get_page_size(h)) / 2);
    }
    update_visible(v);
    return G_SOURCE_REMOVE;
}

/* The scrolled window has a new size, or its contents have. */
static void adjusted(GtkAdjustment *a, gpointer data)
{
    PdfViewer *v = data;
    int width = gtk_widget_get_width(v->scroll);
    if (!v->n)
        return;
    if (width != v->width) {
        v->width = width;
        if (v->fit)
            relayout(v);
    }
    g_idle_remove_by_data(v);
    g_idle_add(restore_place, v);
}

static void scrolled(GtkAdjustment *a, gpointer data)
{
    update_visible(data);
}

static void zoom_by(PdfViewer *v, double factor)
{
    if (!v->n)
        return;
    v->fit = false;
    v->zoomed = true;
    v->zoom = CLAMP(v->zoom * factor, 0.1, 8);
    relayout(v);
}

static void fit_width(PdfViewer *v)
{
    v->fit = true;
    relayout(v);
}

static void go_to_page(PdfViewer *v, int i)
{
    if (v->n)
        gtk_adjustment_set_value(v->vadj, v->top[CLAMP(i, 0, v->n - 1)] - GAP / 2.0);
}

/* ======================================================================== */
/* Finding text                                                              */
/* ======================================================================== */

static void show_hit(PdfViewer *v, int page, int hit, const PdfBox *box)
{
    TfPage *before = v->hit_page >= 0 ? v->page[v->hit_page] : NULL, *p = v->page[page];
    GtkAdjustment *hadj =
        gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(v->scroll));
    if (before) {
        before->hit = -1;
        gtk_widget_queue_draw(GTK_WIDGET(before));
    }
    v->hit_page = page;
    p->hit = hit;
    gtk_widget_queue_draw(GTK_WIDGET(p));
    double y = v->top[page] + box->y * p->point, x = box->x * p->point;
    double high = gtk_adjustment_get_page_size(v->vadj);
    double top = gtk_adjustment_get_value(v->vadj);
    if (y < top + 20 || y + box->height * p->point > top + high - 20)
        gtk_adjustment_set_value(v->vadj, y - high / 3);
    if (gtk_adjustment_get_upper(hadj) > gtk_adjustment_get_page_size(hadj))
        gtk_adjustment_set_value(hadj, x - gtk_adjustment_get_page_size(hadj) / 3);
}

static void pdf_found(int page, GArray *boxes, gpointer data)
{
    PdfViewer *v = data;
    if (!boxes)
        v->page[page]->hit = -1;
    page_set_marks(v->page[page], &v->page[page]->hits, boxes);
}

static void pdf_hit_changed(gpointer data)
{
    PdfViewer *v = data;
    int page, hit;
    PdfBox box;
    g_autofree char *status = pdf_find_status(v->pdf);
    find_bar_say(v->findbar, status);
    if (pdf_hit(v->pdf, &page, &hit, &box) &&
        (page != v->hit_page || hit != v->page[page]->hit))
        show_hit(v, page, hit, &box);
}

static void find(const char *text, int step, gpointer data)
{
    PdfViewer *v = data;
    if (!v->n)
        return;
    if (step) {
        pdf_find_step(v->pdf, step);
        return;
    }
    v->hit_page = -1;
    pdf_find(v->pdf, text, v->shown);
    g_autofree char *status = pdf_find_status(v->pdf);
    find_bar_say(v->findbar, status);
    if (!text)
        find_bar_close(v->findbar, v->scroll);
}

/* ======================================================================== */
/* Selecting and copying text                                                */
/* ======================================================================== */

static void pdf_marked(int page, GArray *boxes, gpointer data)
{
    TfPage *p = ((PdfViewer *)data)->page[page];
    page_set_marks(p, &p->chosen, boxes);
}

/* After a change to v->from or v->to. */
static void choice_changed(PdfViewer *v)
{
    double y = gtk_adjustment_get_value(v->vadj);
    pdf_select(v->pdf, v->from, v->to, v->style, page_at(v, y),
               page_at(v, y + gtk_adjustment_get_page_size(v->vadj)));
}

static void pdf_copied(const char *text, gpointer data)
{
    clipboard_set_secret(text, ((PdfViewer *)data)->base.vault, 0);
}

static void choose_all(PdfViewer *v)
{
    if (!v->n)
        return;
    v->style = PDF_LETTERS;
    v->from = (PdfSpot){0, 0, 0};
    v->to.page = v->n - 1;
    pdf_size(v->pdf, v->to.page, &v->to.x, &v->to.y);
    choice_changed(v);
}

/* Coordinates are those of v->pages. */
static PdfSpot spot_at(PdfViewer *v, double x, double y)
{
    int i = page_at(v, y);
    double w, h;
    graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y);
    (void)!gtk_widget_compute_point(v->pages, GTK_WIDGET(v->page[i]), &p, &p);
    pdf_size(v->pdf, i, &w, &h);
    return (PdfSpot){i, CLAMP(p.x / v->page[i]->point, 0, w),
                     CLAMP(p.y / v->page[i]->point, 0, h)};
}

/* Once: by letters, twice: a word, three times: a line. */
static void text_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    PdfViewer *v = data;
    if (!v->n)
        return;
    gtk_widget_grab_focus(v->scroll);
    v->style = (PdfStyle)(MIN(n, 3) - 1);
    v->from = v->to = spot_at(v, x, y);
    if (n == 1)                     /* nothing yet; see text_pulled_to() */
        v->from.page = -1 - v->from.page;
    choice_changed(v);
}

static void text_pulled_to(PdfViewer *v, double x, double y)
{
    if (v->from.page < 0)
        v->from.page = -1 - v->from.page;
    v->to = spot_at(v, x, y);
    choice_changed(v);
}

/* How far the pointer is into the margins at the top and the bottom, or beyond them. In a
 * window that fills the screen, it could not get any further. */
static double pulled(PdfViewer *v)
{
    const double margin = 24, high = gtk_widget_get_height(v->scroll);
    return v->pull_y < margin          ? v->pull_y - margin
           : v->pull_y > high - margin ? v->pull_y - high + margin : 0;
}

static gboolean text_pull(gpointer data)
{
    PdfViewer *v = data;
    graphene_point_t p = GRAPHENE_POINT_INIT((float)v->pull_x, (float)v->pull_y);
    gtk_adjustment_set_value(v->vadj, gtk_adjustment_get_value(v->vadj) +
                                          CLAMP(pulled(v), -80, 80));
    if (gtk_widget_compute_point(v->scroll, v->pages, &p, &p))
        text_pulled_to(v, p.x, p.y);
    return G_SOURCE_CONTINUE;
}

static void text_drag_begin(GtkGestureDrag *g, double x, double y, gpointer data)
{
    GdkDevice *d = gtk_event_controller_get_current_event_device(GTK_EVENT_CONTROLLER(g));
    /* A finger scrolls. */
    if (d && gdk_device_get_source(d) == GDK_SOURCE_TOUCHSCREEN)
        gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED);
}

static void text_dragged(GtkGestureDrag *g, double dx, double dy, gpointer data)
{
    PdfViewer *v = data;
    double x, y;
    if (!v->n || !gtk_gesture_drag_get_start_point(g, &x, &y) ||
        (v->from.page < 0 && fabs(dx) + fabs(dy) < 4))
        return;
    x += dx;
    y += dy;
    graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y);
    text_pulled_to(v, x, y);
    if (!gtk_widget_compute_point(v->pages, v->scroll, &p, &p))
        return;
    v->pull_x = p.x;
    v->pull_y = p.y;
    if (pulled(v) && !v->pull_timer)
        v->pull_timer = g_timeout_add(40, text_pull, v);
    else if (!pulled(v))
        g_clear_handle_id(&v->pull_timer, g_source_remove);
}

static void text_drag_end(GtkGestureDrag *g, double dx, double dy, gpointer data)
{
    text_dragged(g, dx, dy, data);  /* the last bit can come without an event of its own */
    g_clear_handle_id(&((PdfViewer *)data)->pull_timer, g_source_remove);
}

/* ======================================================================== */
/* Loading                                                                   */
/* ======================================================================== */

static void password_given(int response, GtkWidget *extra, gpointer data)
{
    PdfViewer *v = data;
    if (response == 1 && !v->base.gone) {
        gtk_widget_set_visible(v->spinner, TRUE);
        pdf_open(v->pdf, gtk_editable_get_text(GTK_EDITABLE(extra)));
    } else {
        viewer_leave(&v->base);
    }
    viewer_unref(&v->base);
}

static void ask_password(PdfViewer *v, const char *problem)
{
    static const char *const labels[] = {"Cancel", "Open", NULL};
    GtkWidget *e = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(e), TRUE);
    g_object_set(e, "activates-default", TRUE, NULL);
    name_widget(e, "Password of the PDF");
    GtkWindow *w = dialog_show(v->base.page, "This PDF has a password of its own", problem, e,
                               labels, DIALOG_NORMAL, password_given, viewer_ref(&v->base));
    gtk_window_set_focus(w, e);
}

static void left(int response, GtkWidget *extra, gpointer data)
{
    viewer_leave(data);
    viewer_unref(data);
}

static void pdf_opened(const char *problem, bool wants_password, gpointer data)
{
    static const char *const ok[] = {"OK", NULL};
    PdfViewer *v = data;
    gtk_widget_set_visible(v->spinner, FALSE);
    if (wants_password) {
        ask_password(v, problem);
        return;
    }
    if (problem) {
        dialog_show(v->base.page, "This PDF cannot be shown", problem, NULL, ok,
                    DIALOG_NORMAL, left, viewer_ref(&v->base));
        return;
    }
    v->n = pdf_pages(v->pdf);
    v->page = g_new0(TfPage *, v->n);
    v->top = g_new0(double, v->n + 1);
    for (int i = 0; i < v->n; i++) {
        v->page[i] = g_object_new(TF_TYPE_PAGE, NULL);
        gtk_box_append(GTK_BOX(v->pages), GTK_WIDGET(v->page[i]));
    }
    g_autofree char *count = g_strdup_printf("of %d", v->n);
    gtk_label_set_text(GTK_LABEL(v->count), count);
    gtk_widget_set_visible(v->page_box, TRUE);
    v->width = gtk_widget_get_width(v->scroll);
    v->shown = -1;
    layout(v);
    gtk_widget_grab_focus(v->scroll);
}

static void pdf_drawn(int page, double scale, GBytes *pixels, int w, int h, int stride,
                      gpointer data)
{
    TfPage *p = ((PdfViewer *)data)->page[page];
    g_clear_object(&p->texture);
    p->texture = gdk_memory_texture_new(w, h, GDK_MEMORY_DEFAULT, pixels, (gsize)stride);
    gtk_widget_queue_draw(GTK_WIDGET(p));
}

/* ======================================================================== */
/* The page of the viewer                                                    */
/* ======================================================================== */

static void page_entered(GtkEntry *e, gpointer data)
{
    PdfViewer *v = data;
    int i = atoi(gtk_editable_get_text(GTK_EDITABLE(e)));
    v->shown = -1;
    gtk_widget_grab_focus(v->scroll);
    go_to_page(v, i - 1);
    update_visible(v);
}

static gboolean wheel(GtkEventControllerScroll *c, double dx, double dy, gpointer data)
{
    if (!(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(c)) &
          GDK_CONTROL_MASK))
        return FALSE;
    zoom_by(data, pow(gtk_event_controller_scroll_get_unit(c) ==
                              GDK_SCROLL_UNIT_SURFACE ? 1.01 : 1.15, -dy));
    return TRUE;
}

static void pdf_act(PdfViewer *v, const char *what)
{
    double y = gtk_adjustment_get_value(v->vadj);
    double h = gtk_adjustment_get_page_size(v->vadj);
    if (v->base.gone)
        return;
#define IS(name) g_str_equal(what, name)
    if (IS("leave"))
        viewer_leave(&v->base);
    else if (IS("zoom-in"))
        zoom_by(v, 1.2);
    else if (IS("zoom-out"))
        zoom_by(v, 1 / 1.2);
    else if (IS("fit"))
        fit_width(v);
    else if (IS("find") && v->n) {
        if (!find_bar_is_open(v->findbar))
            find_bar_step(v->findbar, 0);       /* what is still in the field */
        find_bar_open(v->findbar);
    } else if (IS("find-next"))
        find_bar_step(v->findbar, 1);
    else if (IS("find-previous"))
        find_bar_step(v->findbar, -1);
    else if (IS("copy"))
        pdf_copy(v->pdf);
    else if (IS("select-all"))
        choose_all(v);
    else if (IS("fullscreen"))
        main_window_toggle_fullscreen();
    else if (IS("line-up"))
        gtk_adjustment_set_value(v->vadj, y - 60);
    else if (IS("line-down"))
        gtk_adjustment_set_value(v->vadj, y + 60);
    else if (IS("page-up"))
        gtk_adjustment_set_value(v->vadj, y - h * 0.9);
    else if (IS("page-down"))
        gtk_adjustment_set_value(v->vadj, y + h * 0.9);
    else if (IS("previous"))
        go_to_page(v, v->shown - 1);
    else if (IS("next"))
        go_to_page(v, v->shown + 1);
    else if (IS("first"))
        go_to_page(v, 0);
    else if (IS("last"))
        go_to_page(v, v->n - 1);
#undef IS
}

static bool pdf_key(Viewer *base, guint key, GdkModifierType state)
{
    static const struct {
        guint           key;
        GdkModifierType mods;
        const char     *act;
    } keys[] = {
        {GDK_KEY_plus, 0, "zoom-in"}, {GDK_KEY_equal, 0, "zoom-in"},
        {GDK_KEY_plus, GDK_CONTROL_MASK, "zoom-in"},
        {GDK_KEY_equal, GDK_CONTROL_MASK, "zoom-in"},
        {GDK_KEY_KP_Add, 0, "zoom-in"}, {GDK_KEY_minus, 0, "zoom-out"},
        {GDK_KEY_minus, GDK_CONTROL_MASK, "zoom-out"},
        {GDK_KEY_KP_Subtract, 0, "zoom-out"}, {GDK_KEY_0, 0, "fit"},
        {GDK_KEY_0, GDK_CONTROL_MASK, "fit"}, {GDK_KEY_Up, 0, "line-up"},
        {GDK_KEY_Down, 0, "line-down"}, {GDK_KEY_Page_Up, 0, "page-up"},
        {GDK_KEY_Page_Down, 0, "page-down"}, {GDK_KEY_space, 0, "page-down"},
        {GDK_KEY_space, GDK_SHIFT_MASK, "page-up"}, {GDK_KEY_Left, 0, "previous"},
        {GDK_KEY_Right, 0, "next"}, {GDK_KEY_Home, 0, "first"},
        {GDK_KEY_End, 0, "last"}, {GDK_KEY_f, 0, "fullscreen"},
        {GDK_KEY_F11, 0, "fullscreen"}, {GDK_KEY_f, GDK_CONTROL_MASK, "find"},
        {GDK_KEY_F3, 0, "find-next"}, {GDK_KEY_F3, GDK_SHIFT_MASK, "find-previous"},
        {GDK_KEY_c, GDK_CONTROL_MASK, "copy"},
        {GDK_KEY_a, GDK_CONTROL_MASK, "select-all"}};
    PdfViewer *v = (PdfViewer *)base;
    if (key == GDK_KEY_Escape && !state && find_bar_is_open(v->findbar)) {
        find(NULL, 0, v);
        return true;
    }
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++)
        if (key == keys[i].key && state == keys[i].mods) {
            pdf_act((PdfViewer *)base, keys[i].act);
            return true;
        }
    return false;
}

static void clicked(GtkWidget *b, gpointer data)
{
    pdf_act(data, g_object_get_data(G_OBJECT(b), "act"));
}

static GtkWidget *act_button(PdfViewer *v, const char *icon, const char *tip,
                             const char *act)
{
    GtkWidget *b = viewer_button(icon, tip);
    g_object_set_data(G_OBJECT(b), "act", (gpointer)act);
    g_signal_connect(b, "clicked", G_CALLBACK(clicked), v);
    return b;
}

static void pdf_stop(Viewer *base)
{
    PdfViewer *v = (PdfViewer *)base;
    g_clear_pointer(&v->pdf, pdf_free);
    v->n = 0;
    g_clear_handle_id(&v->pull_timer, g_source_remove);
    g_idle_remove_by_data(v);
    g_signal_handlers_disconnect_by_data(v->vadj, v);
}

static void pdf_viewer_free(Viewer *base)
{
    PdfViewer *v = (PdfViewer *)base;
    g_free(v->page);
    g_free(v->top);
    g_free(v);
}

Viewer *pdf_viewer_new(Explorer *ex, const char *path)
{
    static const PdfFuncs funcs = {pdf_opened, pdf_drawn, pdf_found, pdf_marked,
                                   pdf_hit_changed, pdf_copied};
    PdfViewer *v = g_new0(PdfViewer, 1);
    GtkWidget *end, *overlay = gtk_overlay_new();
    viewer_base_init(&v->base, ex, path);
    v->base.key = pdf_key;
    v->base.stop = pdf_stop;
    v->base.free = pdf_viewer_free;
    v->fit = true;
    v->keep_page = v->hit_page = v->from.page = -1;
    v->pdf = pdf_new(v->base.vault, path, &funcs, v);
    v->base.page = vbox(0);

    g_autofree char *name = display_name(vault_path_name(path));
    v->title = label_new(name, "heading");
    gtk_widget_set_margin_start(v->title, 6);
    GtkWidget *bar = toolbar_new(act_button(v, ICON("back"), "Back to the files", "leave"),
                                 v->title, &end);
    v->entry = gtk_entry_new();
    gtk_editable_set_width_chars(GTK_EDITABLE(v->entry), 4);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(v->entry), 4);
    gtk_entry_set_alignment(GTK_ENTRY(v->entry), 0.5);
    gtk_widget_add_css_class(v->entry, "small");
    gtk_widget_set_tooltip_text(v->entry, "Page");
    name_widget(v->entry, "Page");
    g_signal_connect(v->entry, "activate", G_CALLBACK(page_entered), v);
    v->count = label_new("", "dim");
    v->page_box = hbox(8);
    box_add(v->page_box, v->entry, v->count, NULL);
    gtk_widget_set_margin_end(v->page_box, 12);
    gtk_widget_set_valign(v->page_box, GTK_ALIGN_CENTER);
    gtk_widget_set_visible(v->page_box, FALSE);
    v->percent = gtk_label_new("");
    gtk_label_set_width_chars(GTK_LABEL(v->percent), 5);
    gtk_widget_add_css_class(v->percent, "numeric");
    gtk_widget_add_css_class(v->percent, "dim");
    box_add(end, act_button(v, ICON("search"), "Find (Ctrl+F)", "find"), v->page_box,
            act_button(v, ICON("zoom-out"), "Smaller", "zoom-out"),
            v->percent, act_button(v, ICON("zoom-in"), "Larger", "zoom-in"),
            act_button(v, ICON("fit"), "Fit the width", "fit"),
            act_button(v, ICON("fullscreen"), "Full screen", "fullscreen"), NULL);

    v->pages = vbox(GAP);
    gtk_widget_add_css_class(v->pages, "pages");
    gtk_widget_set_margin_start(v->pages, 0);
    gtk_widget_set_cursor_from_name(v->pages, "text");
    GtkGesture *click = gtk_gesture_click_new(), *drag = gtk_gesture_drag_new();
    g_signal_connect(click, "pressed", G_CALLBACK(text_pressed), v);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(text_drag_begin), v);
    g_signal_connect(drag, "drag-update", G_CALLBACK(text_dragged), v);
    g_signal_connect(drag, "drag-end", G_CALLBACK(text_drag_end), v);
    gtk_widget_add_controller(v->pages, GTK_EVENT_CONTROLLER(click));
    gtk_widget_add_controller(v->pages, GTK_EVENT_CONTROLLER(drag));
    gtk_gesture_group(drag, click);
    v->scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(v->scroll), v->pages);
    gtk_widget_set_vexpand(v->scroll, TRUE);
    gtk_widget_set_focusable(v->scroll, TRUE);
    v->base.content = v->scroll;
    name_widget(v->scroll, name);
    v->vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(v->scroll));
    g_signal_connect(v->vadj, "changed", G_CALLBACK(adjusted), v);
    g_signal_connect(v->vadj, "value-changed", G_CALLBACK(scrolled), v);
    v->wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    gtk_event_controller_set_propagation_phase(v->wheel, GTK_PHASE_CAPTURE);
    g_signal_connect(v->wheel, "scroll", G_CALLBACK(wheel), v);
    gtk_widget_add_controller(v->scroll, v->wheel);

    v->spinner = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(v->spinner));
    gtk_widget_set_size_request(v->spinner, 32, 32);
    gtk_widget_set_halign(v->spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->spinner, GTK_ALIGN_CENTER);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), v->scroll);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->spinner);
    v->findbar = find_bar_new("Find in this document", find, v);
    box_add(v->base.page, bar, find_bar_widget(v->findbar), overlay, NULL);
    pdf_open(v->pdf, NULL);
    return &v->base;
}
