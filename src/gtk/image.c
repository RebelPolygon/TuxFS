/* TuxFS - looking at pictures.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Like DroidFS's viewer: zoom, turning (and keeping it turned), the next and the
 * previous picture, a slide show, deleting. */
#include <math.h>
#include <string.h>

#include "app/play.h"
#include "ui.h"

/* Newer versions of gdk-pixbuf want programs to do without its animations, but GTK has
 * nothing else for them. */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS

#define MAX_FILE        (512 << 20)
#define MAX_PIXELS      8192    /* per side; what graphics cards can hold */
/* Most kinds of pictures are decoded at their full size, whatever is needed. Of those
 * above LARGE, only one at a time is. A pixel takes 4 bytes. */
#define LARGE           (16 << 20)
#define MOST            (400 << 20)
#define MOST_PREVIEW    (100 << 20)
#define SLIDE_SECONDS   4
#define HIDE_SECONDS    3

/* ======================================================================== */
/* Decoding                                                                  */
/* ======================================================================== */

typedef struct {
    int    max;                     /* per side */
    gint64 most;                    /* pixels before scaling */
    bool   scales;                  /* while decoding, see jpeg_scales() */
    bool   holds, too_large;
} Decoding;

static GMutex one_large;

static void size_known(GdkPixbufLoader *l, int w, int h, gpointer data)
{
    Decoding *d = data;
    gint64 pixels = (gint64)w * h;
    if (!d->scales && pixels > d->most) {
        d->too_large = true;
        gdk_pixbuf_loader_set_size(l, 0, 0);            /* ends it */
        return;
    }
    if (!d->scales && pixels > LARGE && !d->holds) {
        g_mutex_lock(&one_large);
        d->holds = true;
    }
    if (w > d->max || h > d->max) {
        double k = MIN((double)d->max / w, (double)d->max / h);
        gdk_pixbuf_loader_set_size(l, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)));
    }
}

/* animation may be NULL. Pictures larger than max_size are scaled down. */
static GdkPixbuf *decode(GBytes *data, int max_size, gint64 most,
                         GdkPixbufAnimation **animation, GError **error)
{
    gsize n;
    const guchar *p = g_bytes_get_data(data, &n);
    GdkPixbufLoader *l = gdk_pixbuf_loader_new();
    GdkPixbuf *result = NULL;
    Decoding d = {.max = max_size, .most = most, .scales = jpeg_scales(data)};
    if (!d.scales && n > 2 && p[0] == 0xff && p[1] == 0xd8)
        d.most /= 2;                /* it takes twice as much for each pixel */
    g_signal_connect(l, "size-prepared", G_CALLBACK(size_known), &d);
    bool ok = gdk_pixbuf_loader_write(l, p, n, error);
    /* Has to be closed in any case. A picture cut short is still shown. */
    gdk_pixbuf_loader_close(l, ok ? error : NULL);
    if (d.too_large) {
        if (error)
            g_clear_error(error);
        g_set_error_literal(error, GDK_PIXBUF_ERROR,
                            GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY,
                            "This picture is too large to be shown here.");
        g_object_unref(l);
        return NULL;
    }
    GdkPixbuf *pix = gdk_pixbuf_loader_get_pixbuf(l);
    if (pix) {
        g_clear_error(error);
        result = gdk_pixbuf_apply_embedded_orientation(pix);
        GdkPixbufAnimation *a = gdk_pixbuf_loader_get_animation(l);
        if (animation && a && !gdk_pixbuf_animation_is_static_image(a))
            *animation = g_object_ref(a);
    } else if (error) {
        const char *problem = picture_problem(data);
        if (problem)
            g_clear_error(error);
        if (!*error)
            g_set_error_literal(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_FAILED,
                                problem ? problem : "There is no picture in this file");
    }
    g_object_unref(l);
    if (d.holds)
        g_mutex_unlock(&one_large);
    return result;
}

GdkPixbuf *image_decode(GBytes *data, int max_size, GError **error)
{
    return decode(data, max_size, MOST_PREVIEW, NULL, error);
}

static GdkTexture *texture_of(GdkPixbuf *p)
{
    g_autoptr(GBytes) bytes = gdk_pixbuf_read_pixel_bytes(p);
    return gdk_memory_texture_new(
        gdk_pixbuf_get_width(p), gdk_pixbuf_get_height(p),
        gdk_pixbuf_get_has_alpha(p) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
        bytes, (gsize)gdk_pixbuf_get_rowstride(p));
}

/* GStreamer knows films, and some formats that gdk-pixbuf may lack, such as WebP. size: 0 for
 * the whole picture */
static GdkTexture *other_decoder(Vault *vault, const char *path, int size)
{
    int w, h;
    g_autoptr(GBytes) pixels = player_still(vault, path, &w, &h);
    if (!pixels)
        return NULL;
    g_autoptr(GdkPixbuf) full = gdk_pixbuf_new_from_bytes(pixels, GDK_COLORSPACE_RGB, TRUE, 8,
                                                          w, h, w * 4);
    double k = size ? MIN(1, MIN((double)size / w, (double)size / h)) : 1;
    g_autoptr(GdkPixbuf) small = gdk_pixbuf_scale_simple(
        full, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)), GDK_INTERP_BILINEAR);
    return texture_of(small);
}

static bool only_too_large(const GError *e)
{
    return g_error_matches(e, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_INSUFFICIENT_MEMORY);
}

gpointer front_thumbnail(Vault *vault, const char *path, FileKind kind, int size)
{
    g_autoptr(GBytes) data = NULL;
    g_autoptr(GError) e = NULL;
    if (kind == FILE_VIDEO)
        return other_decoder(vault, path, size);
    if (vault_load(vault, path, 64 << 20, &data))
        return NULL;
    g_autoptr(GdkPixbuf) p = image_decode(data, size, &e);
    return p ? texture_of(p) : only_too_large(e) ? NULL : other_decoder(vault, path, size);
}

void front_thumbnail_free(gpointer thumb)
{
    g_object_unref(thumb);
}

GBytes *front_turned_png(GBytes *file, int quarters, GError **error)
{
    char *buf = NULL;
    gsize len;
    g_autoptr(GdkPixbuf) pix = decode(file, G_MAXINT, MOST, NULL, error);
    if (!pix)
        return NULL;
    g_autofree char *profile = g_strdup(gdk_pixbuf_get_option(pix, "icc-profile"));
    g_autoptr(GdkPixbuf) rot = gdk_pixbuf_rotate_simple(
        pix, quarters == 1   ? GDK_PIXBUF_ROTATE_CLOCKWISE
             : quarters == 2 ? GDK_PIXBUF_ROTATE_UPSIDEDOWN
                             : GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE);
    if (!rot || !gdk_pixbuf_save_to_buffer(rot, &buf, &len, "png", error,
                                           profile ? "icc-profile" : NULL, profile, NULL))
        return NULL;
    return g_bytes_new_take(buf, len);
}

/* ======================================================================== */
/* The widget that shows a picture                                           */
/* ======================================================================== */

#define TF_TYPE_STAGE (tf_stage_get_type())
G_DECLARE_FINAL_TYPE(TfStage, tf_stage, TF, STAGE, GtkWidget)

struct _TfStage {
    GtkWidget   parent;
    GdkTexture *texture;
    int         quarters;           /* turns to the right */
    bool        fit;                /* the whole picture, whatever the size */
    double      zoom;               /* logical pixels per picture pixel */
    double      x, y;               /* of the picture, in the middle, turned */
    double      drag_x, drag_y, pinch;
    double      mouse_x, mouse_y;
};
G_DEFINE_FINAL_TYPE(TfStage, tf_stage, GTK_TYPE_WIDGET)

/* Size as shown at 100 %, after turning. */
static void stage_extent(TfStage *s, double *w, double *h)
{
    *w = s->texture ? gdk_texture_get_width(s->texture) : 0;
    *h = s->texture ? gdk_texture_get_height(s->texture) : 0;
    if (s->quarters & 1) {
        double t = *w;
        *w = *h;
        *h = t;
    }
}

static double stage_scale(TfStage *s)
{
    return gtk_widget_get_scale_factor(GTK_WIDGET(s));
}

static void stage_settle(TfStage *s)
{
    double w, h;
    double ww = gtk_widget_get_width(GTK_WIDGET(s));
    double wh = gtk_widget_get_height(GTK_WIDGET(s));
    stage_extent(s, &w, &h);
    if (!w || !h || ww <= 0 || wh <= 0)
        return;
    if (s->fit)                     /* but small ones are not blown up */
        s->zoom = MIN(1 / stage_scale(s), MIN(ww / w, wh / h));
    /* No empty space beyond the edge that could be avoided. */
    double hw = ww / 2 / s->zoom, hh = wh / 2 / s->zoom;
    s->x = w <= 2 * hw ? w / 2 : CLAMP(s->x, hw, w - hw);
    s->y = h <= 2 * hh ? h / 2 : CLAMP(s->y, hh, h - hh);
}

static void stage_snapshot(GtkWidget *widget, GtkSnapshot *snap)
{
    TfStage *s = TF_STAGE(widget);
    float ww = (float)gtk_widget_get_width(widget);
    float wh = (float)gtk_widget_get_height(widget);
    double w, h;
    if (!s->texture)
        return;
    stage_settle(s);
    stage_extent(s, &w, &h);
    float tw = (float)gdk_texture_get_width(s->texture);
    float th = (float)gdk_texture_get_height(s->texture);
    double device = s->zoom * stage_scale(s);
    gtk_snapshot_push_clip(snap, &GRAPHENE_RECT_INIT(0, 0, ww, wh));
    gtk_snapshot_translate(snap, &GRAPHENE_POINT_INIT(
        (float)round(ww / 2 + (w / 2 - s->x) * s->zoom),
        (float)round(wh / 2 + (h / 2 - s->y) * s->zoom)));
    gtk_snapshot_rotate(snap, (float)(90 * s->quarters));
    gtk_snapshot_scale(snap, (float)s->zoom, (float)s->zoom);
    gtk_snapshot_append_scaled_texture(
        snap, s->texture,
        device < 1 ? GSK_SCALING_FILTER_TRILINEAR
        : device < 4 ? GSK_SCALING_FILTER_LINEAR : GSK_SCALING_FILTER_NEAREST,
        &GRAPHENE_RECT_INIT(-tw / 2, -th / 2, tw, th));
    gtk_snapshot_pop(snap);
}

/* Zooms so that what is at (px, py) of the widget stays there. */
static void stage_zoom_to(TfStage *s, double zoom, double px, double py)
{
    double dx = px - gtk_widget_get_width(GTK_WIDGET(s)) / 2.0;
    double dy = py - gtk_widget_get_height(GTK_WIDGET(s)) / 2.0;
    double w, h;
    stage_settle(s);
    stage_extent(s, &w, &h);
    double least = MIN(1 / stage_scale(s),
                       MIN(gtk_widget_get_width(GTK_WIDGET(s)) / w,
                           gtk_widget_get_height(GTK_WIDGET(s)) / h));
    zoom = MIN(zoom, 40);
    s->fit = zoom <= least * 1.001;
    zoom = MAX(zoom, least);
    s->x += dx / s->zoom - dx / zoom;
    s->y += dy / s->zoom - dy / zoom;
    s->zoom = zoom;
    gtk_widget_queue_draw(GTK_WIDGET(s));
}

static void stage_zoom_by(TfStage *s, double factor)
{
    stage_zoom_to(s, s->zoom * factor, gtk_widget_get_width(GTK_WIDGET(s)) / 2.0,
                  gtk_widget_get_height(GTK_WIDGET(s)) / 2.0);
}

static void stage_fit(TfStage *s)
{
    s->fit = true;
    gtk_widget_queue_draw(GTK_WIDGET(s));
}

static void stage_set(TfStage *s, GdkTexture *t, bool keep_view)
{
    g_set_object(&s->texture, t);
    if (!keep_view) {
        s->quarters = 0;
        s->fit = true;
        s->x = s->y = 0;
    }
    gtk_widget_queue_draw(GTK_WIDGET(s));
}

static void stage_turn(TfStage *s, int quarters)
{
    s->quarters = (s->quarters + quarters + 4) & 3;
    s->fit = true;
    gtk_widget_queue_draw(GTK_WIDGET(s));
}

static void drag_begin(GtkGestureDrag *g, double x, double y, gpointer data)
{
    TfStage *s = data;
    s->drag_x = s->x;
    s->drag_y = s->y;
    if (!s->fit)
        gtk_widget_set_cursor_from_name(GTK_WIDGET(s), "grabbing");
}

static void drag_update(GtkGestureDrag *g, double dx, double dy, gpointer data)
{
    TfStage *s = data;
    s->x = s->drag_x - dx / s->zoom;
    s->y = s->drag_y - dy / s->zoom;
    gtk_widget_queue_draw(GTK_WIDGET(s));
}

static void drag_end(GtkGestureDrag *g, double dx, double dy, gpointer data)
{
    gtk_widget_set_cursor(GTK_WIDGET(data), NULL);
}

static gboolean scrolled(GtkEventControllerScroll *c, double dx, double dy,
                         gpointer data)
{
    TfStage *s = data;
    GdkModifierType mods =
        gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(c));
    bool touchpad =
        gtk_event_controller_scroll_get_unit(c) == GDK_SCROLL_UNIT_SURFACE;
    if (!s->texture)
        return FALSE;
    if (touchpad && !(mods & GDK_CONTROL_MASK)) {
        s->x += dx / s->zoom;
        s->y += dy / s->zoom;
        gtk_widget_queue_draw(GTK_WIDGET(s));
    } else {
        stage_zoom_to(s, s->zoom * pow(touchpad ? 1.01 : 1.25, -dy), s->mouse_x,
                      s->mouse_y);
    }
    return TRUE;
}

static void mouse_moved(GtkEventControllerMotion *c, double x, double y,
                        gpointer data)
{
    TfStage *s = data;
    s->mouse_x = x;
    s->mouse_y = y;
}

static void pinch_begin(GtkGesture *g, GdkEventSequence *seq, gpointer data)
{
    TfStage *s = data;
    s->pinch = s->zoom;
}

static void pinched(GtkGestureZoom *g, double scale, gpointer data)
{
    TfStage *s = data;
    double x = s->mouse_x, y = s->mouse_y;
    gtk_gesture_get_bounding_box_center(GTK_GESTURE(g), &x, &y);
    if (s->texture)
        stage_zoom_to(s, s->pinch * scale, x, y);
}

static void clicked(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    TfStage *s = data;
    if (n != 2 || !s->texture)
        return;
    double full = 1 / stage_scale(s);
    if (s->fit)                     /* small pictures get larger instead */
        stage_zoom_to(s, s->zoom < full * 0.95 ? full : full * 3, x, y);
    else
        stage_fit(s);
}

static void tf_stage_dispose(GObject *o)
{
    g_clear_object(&TF_STAGE(o)->texture);
    G_OBJECT_CLASS(tf_stage_parent_class)->dispose(o);
}

static void tf_stage_class_init(TfStageClass *c)
{
    G_OBJECT_CLASS(c)->dispose = tf_stage_dispose;
    GTK_WIDGET_CLASS(c)->snapshot = stage_snapshot;
}

static void tf_stage_init(TfStage *s)
{
    GtkWidget *w = GTK_WIDGET(s);
    GtkGesture *drag = gtk_gesture_drag_new(), *zoom = gtk_gesture_zoom_new();
    GtkGesture *click = gtk_gesture_click_new();
    GtkEventController *motion = gtk_event_controller_motion_new();
    GtkEventController *scroll = gtk_event_controller_scroll_new(
        GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
    s->fit = true;
    s->zoom = 1;
    gtk_widget_set_hexpand(w, TRUE);
    gtk_widget_set_vexpand(w, TRUE);
    g_signal_connect(drag, "drag-begin", G_CALLBACK(drag_begin), s);
    g_signal_connect(drag, "drag-update", G_CALLBACK(drag_update), s);
    g_signal_connect(drag, "drag-end", G_CALLBACK(drag_end), s);
    g_signal_connect(zoom, "begin", G_CALLBACK(pinch_begin), s);
    g_signal_connect(zoom, "scale-changed", G_CALLBACK(pinched), s);
    g_signal_connect(click, "pressed", G_CALLBACK(clicked), s);
    g_signal_connect(motion, "motion", G_CALLBACK(mouse_moved), s);
    g_signal_connect(scroll, "scroll", G_CALLBACK(scrolled), s);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(drag));
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(zoom));
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(click));
    gtk_widget_add_controller(w, motion);
    gtk_widget_add_controller(w, scroll);
}

/* ======================================================================== */
/* The viewer                                                                */
/* ======================================================================== */

typedef struct {
    Viewer      base;
    GPtrArray  *list;               /* paths */
    guint       at;
    TfStage    *stage;
    GtkWidget  *title, *count, *percent, *save, *slides, *spinner, *problem;
    Osd        *osd;
    GHashTable *pictures;           /* path -> Picture: this one and those near */
    guint       slide_timer, frame_timer;
    GdkPixbufAnimationIter *frames;
    bool        delete_asked;
} ImageViewer;

/* A picture that is loaded or being loaded. */
typedef struct {
    int         refs;               /* the table, and the thread */
    ImageViewer *viewer;            /* NULL once nobody waits for it */
    Vault      *vault;
    char       *path;
    bool        ready;
    bool        can_turn;           /* and keep it that way */
    GdkTexture *texture;
    GdkPixbufAnimation *animation;
    char       *error;
} Picture;

static void picture_unref(gpointer data)
{
    Picture *p = data;
    if (--p->refs)
        return;
    vault_unref(p->vault);
    g_free(p->path);
    g_free(p->error);
    g_clear_object(&p->texture);
    g_clear_object(&p->animation);
    g_free(p);
}

static void picture_forget(gpointer data)
{
    ((Picture *)data)->viewer = NULL;
    picture_unref(data);
}

static void picture_run(gpointer data)
{
    Picture *p = data;
    g_autoptr(GBytes) bytes = NULL;
    g_autoptr(GError) e = NULL;
    int r = vault_load(p->vault, p->path, MAX_FILE, &bytes);
    if (r) {
        p->error = g_strdup(error_advice(r));
    } else {
        g_autoptr(GdkPixbuf) pix = decode(bytes, MAX_PIXELS, MOST, &p->animation, &e);
        p->can_turn = pix && picture_can_turn(bytes);
        p->texture = pix ? texture_of(pix)
                     : only_too_large(e) ? NULL : other_decoder(p->vault, p->path, 0);
        if (!p->texture)
            p->error = g_strdup(e->message);
    }
}

static void show_picture(ImageViewer *v);

static void picture_done(gpointer data)
{
    Picture *p = data;
    p->ready = true;
    if (p->viewer && !p->viewer->base.gone && g_str_equal(p->path, p->viewer->base.path))
        show_picture(p->viewer);
    picture_unref(p);
}

static Picture *picture_get(ImageViewer *v, const char *path)
{
    Picture *p = g_hash_table_lookup(v->pictures, path);
    if (p)
        return p;
    p = g_new0(Picture, 1);
    p->refs = 2;
    p->viewer = v;
    p->vault = vault_ref(v->base.vault);
    p->path = g_strdup(path);
    g_hash_table_insert(v->pictures, p->path, p);
    run_async(picture_run, picture_done, p);
    return p;
}

static const char *neighbour(ImageViewer *v, int step)
{
    guint n = v->list->len;
    return v->list->pdata[(v->at + n + (guint)((int)n + step) % n) % n];
}

static gboolean next_frame(gpointer data)
{
    ImageViewer *v = data;
    v->frame_timer = 0;
    if (gdk_pixbuf_animation_iter_advance(v->frames, NULL)) {
        g_autoptr(GdkTexture) t =
            texture_of(gdk_pixbuf_animation_iter_get_pixbuf(v->frames));
        stage_set(v->stage, t, true);
    }
    int ms = gdk_pixbuf_animation_iter_get_delay_time(v->frames);
    if (ms >= 0)
        v->frame_timer = g_timeout_add((guint)MAX(ms, 20), next_frame, v);
    return G_SOURCE_REMOVE;
}

static void stop_frames(ImageViewer *v)
{
    g_clear_handle_id(&v->frame_timer, g_source_remove);
    g_clear_object(&v->frames);
}

/* Whether it was turned, and could be saved like that. */
static bool worth_saving(ImageViewer *v)
{
    const Picture *p = g_hash_table_lookup(v->pictures, v->base.path);
    return v->stage->quarters && p && p->can_turn && !vault_read_only(v->base.vault);
}

static void update_buttons(ImageViewer *v)
{
    gtk_widget_set_visible(v->save, worth_saving(v));
}

/* Displays v->base.path, once it is loaded. */
static void show_picture(ImageViewer *v)
{
    Picture *p = picture_get(v, v->base.path);
    g_autofree char *name = display_name(vault_path_name(v->base.path));
    g_autofree char *count = g_strdup_printf("%u of %u", v->at + 1, v->list->len);
    gtk_label_set_text(GTK_LABEL(v->title), name);
    name_widget(GTK_WIDGET(v->stage), name);
    gtk_label_set_text(GTK_LABEL(v->count), count);
    gtk_widget_set_visible(v->count, v->list->len > 1);
    stop_frames(v);
    gtk_widget_set_visible(v->spinner, !p->ready);
    gtk_widget_set_visible(v->problem, p->error != NULL);
    if (!p->ready)
        return;                     /* the previous one stays until then */
    stage_set(v->stage, p->texture, false);
    if (p->error)
        gtk_label_set_text(GTK_LABEL(v->problem), p->error);
    if (p->animation) {
        v->frames = gdk_pixbuf_animation_get_iter(p->animation, NULL);
        next_frame(v);
    }
    update_buttons(v);
    /* Have the next one ready, and keep just those around this one. */
    if (v->list->len > 1) {
        GHashTableIter it;
        gpointer path;
        const char *before = neighbour(v, -1), *after = neighbour(v, 1);
        picture_get(v, after);
        g_hash_table_iter_init(&it, v->pictures);
        while (g_hash_table_iter_next(&it, &path, NULL))
            if (!g_str_equal(path, before) && !g_str_equal(path, after) &&
                !g_str_equal(path, v->base.path))
                g_hash_table_iter_remove(&it);
    }
}

static void go_to(ImageViewer *v, guint at)
{
    v->at = at;
    g_free(v->base.path);
    v->base.path = g_strdup(v->list->pdata[at]);
    v->stage->quarters = 0;
    show_picture(v);
}

/* ---- turned pictures -------------------------------------------------------------- */

typedef struct {
    ImageViewer *v;
    int          step;              /* 0: leave the viewer */
} After;

static void go_on(ImageViewer *v, int step)
{
    if (!step) {
        viewer_leave(&v->base);
        return;
    }
    go_to(v, (v->at + v->list->len + (guint)((int)v->list->len + step)) %
                 v->list->len);
}

static bool save_now(ImageViewer *v)
{
    g_autoptr(GError) e = NULL;
    int quarters = v->stage->quarters;
    if (!quarters)
        return true;
    if (!picture_save_turned(v->base.vault, v->base.path, quarters, &e)) {
        tell("The picture was not saved", e->message);
        return false;
    }
    /* Same as what is on the screen, but decode it again to be sure. */
    g_hash_table_remove(v->pictures, v->base.path);
    toast("Saved");
    return true;
}

static void turn_answered(int response, GtkWidget *extra, gpointer data)
{
    After *a = data;
    if (!a->v->base.gone && (response == 2 ? save_now(a->v) : response == 1)) {
        a->v->stage->quarters = 0;
        go_on(a->v, a->step);
    }
    viewer_unref(&a->v->base);
    g_free(a);
}

/* Goes elsewhere, but asks first if a picture was turned. */
static void move(ImageViewer *v, int step)
{
    static const char *const labels[] = {"Cancel", "Don't save", "Save", NULL};
    if (step && v->list->len < 2)
        return;
    if (!worth_saving(v)) {
        go_on(v, step);
        return;
    }
    After *a = g_new(After, 1);
    *a = (After){v, step};
    viewer_ref(&v->base);
    dialog_show(v->base.page, "Keep the picture turned?",
                "It was turned, but that is not saved yet.", NULL, labels,
                DIALOG_NORMAL, turn_answered, a);
}

static void turn(ImageViewer *v, int quarters)
{
    if (v->frames || !v->stage->texture)
        return;
    stage_turn(v->stage, quarters);
    update_buttons(v);
}

/* ---- slide show --------------------------------------------------------------------- */

static gboolean next_slide(gpointer data)
{
    ImageViewer *v = data;
    Picture *p = g_hash_table_lookup(v->pictures, v->base.path);
    if (p && p->ready && !v->stage->quarters)
        go_on(v, 1);
    guard_activity();
    return G_SOURCE_CONTINUE;
}

static void toggle_slides(ImageViewer *v)
{
    GtkWidget *icon = gtk_button_get_child(GTK_BUTTON(v->slides));
    if (v->slide_timer) {
        g_clear_handle_id(&v->slide_timer, g_source_remove);
    } else if (v->list->len > 1) {
        v->slide_timer = g_timeout_add_seconds(SLIDE_SECONDS, next_slide, v);
    }
    gtk_image_set_from_icon_name(GTK_IMAGE(icon), v->slide_timer ? ICON("pause")
                                                                 : ICON("slideshow"));
    const char *what = v->slide_timer ? "Stop the slide show" : "Slide show";
    gtk_widget_set_tooltip_text(v->slides, what);
    name_widget(v->slides, what);
    osd_set_hiding(v->osd, v->slide_timer || main_window_is_fullscreen());
}

/* ---- deleting -------------------------------------------------------------------------- */

typedef struct {
    ImageViewer *v;
    char        *path;              /* what the question was about */
} Deletion;

static void delete_now(ImageViewer *v, const char *path)
{
    guint i;
    int r = vault_unlink(v->base.vault, path);
    if (r) {
        toast("The picture was not deleted: %s", g_strerror(-r));
        return;
    }
    toast("Deleted");
    if (!g_ptr_array_find_with_equal_func(v->list, path, g_str_equal, &i))
        return;
    bool shown = i == v->at;
    g_ptr_array_remove_index(v->list, i);
    if (!v->list->len) {
        viewer_leave(&v->base);
    } else if (shown) {
        v->stage->quarters = 0;
        go_to(v, i % v->list->len);
    } else if (i < v->at) {
        v->at--;
    }
}

static void delete_answered(int response, GtkWidget *extra, gpointer data)
{
    Deletion *d = data;
    if (response == 1 && !d->v->base.gone)
        delete_now(d->v, d->path);
    viewer_unref(&d->v->base);
    g_free(d->path);
    g_free(d);
}

static void ask_delete(ImageViewer *v)
{
    static const char *const labels[] = {"Cancel", "Delete", NULL};
    g_autofree char *name = display_name(vault_path_name(v->base.path));
    g_autofree char *title = g_strdup_printf("Delete “%s”?", name);
    if (vault_read_only(v->base.vault))
        return;
    if (v->slide_timer)
        toggle_slides(v);
    Deletion *d = g_new(Deletion, 1);
    *d = (Deletion){v, g_strdup(v->base.path)};
    viewer_ref(&v->base);
    dialog_show(v->base.page, title,
                "There is no trash can in a vault. This cannot be undone.", NULL, labels,
                DIALOG_DESTRUCTIVE, delete_answered, d);
}

/* ---- the rest ------------------------------------------------------------------------------ */

static void image_act(ImageViewer *v, const char *what)
{
    if (g_str_equal(what, "leave"))
        move(v, 0);
    else if (g_str_equal(what, "previous"))
        move(v, -1);
    else if (g_str_equal(what, "next"))
        move(v, 1);
    else if (g_str_equal(what, "left"))
        turn(v, -1);
    else if (g_str_equal(what, "right"))
        turn(v, 1);
    else if (g_str_equal(what, "save")) {
        if (save_now(v))
            go_to(v, v->at);
    } else if (g_str_equal(what, "zoom-in"))
        stage_zoom_by(v->stage, 1.25);
    else if (g_str_equal(what, "zoom-out"))
        stage_zoom_by(v->stage, 1 / 1.25);
    else if (g_str_equal(what, "fit"))
        stage_fit(v->stage);
    else if (g_str_equal(what, "full-size"))
        stage_zoom_by(v->stage, 1 / stage_scale(v->stage) / v->stage->zoom);
    else if (g_str_equal(what, "slides"))
        toggle_slides(v);
    else if (g_str_equal(what, "delete"))
        ask_delete(v);
    else if (g_str_equal(what, "fullscreen")) {
        main_window_toggle_fullscreen();
        osd_set_hiding(v->osd, main_window_is_fullscreen() || v->slide_timer);
    }
}

static void button_clicked(GtkWidget *b, gpointer data)
{
    image_act(data, g_object_get_data(G_OBJECT(b), "act"));
}

static GtkWidget *act_button(ImageViewer *v, const char *icon, const char *tip,
                             const char *act)
{
    GtkWidget *b = viewer_button(icon, tip);
    g_object_set_data(G_OBJECT(b), "act", (gpointer)act);
    g_signal_connect(b, "clicked", G_CALLBACK(button_clicked), v);
    return b;
}

static bool image_key(Viewer *base, guint key, GdkModifierType state)
{
    static const struct {
        guint           key;
        GdkModifierType mods;
        const char     *act;
    } keys[] = {
        {GDK_KEY_Left, 0, "previous"}, {GDK_KEY_Page_Up, 0, "previous"},
        {GDK_KEY_Right, 0, "next"}, {GDK_KEY_Page_Down, 0, "next"},
        {GDK_KEY_plus, 0, "zoom-in"}, {GDK_KEY_equal, 0, "zoom-in"},
        {GDK_KEY_KP_Add, 0, "zoom-in"},
        {GDK_KEY_minus, 0, "zoom-out"}, {GDK_KEY_KP_Subtract, 0, "zoom-out"},
        {GDK_KEY_0, 0, "fit"}, {GDK_KEY_1, 0, "full-size"},
        {GDK_KEY_l, 0, "left"}, {GDK_KEY_r, 0, "right"},
        {GDK_KEY_s, GDK_CONTROL_MASK, "save"},
        {GDK_KEY_space, 0, "slides"}, {GDK_KEY_f, 0, "fullscreen"},
        {GDK_KEY_F11, 0, "fullscreen"}, {GDK_KEY_Delete, 0, "delete"}};
    if (key == GDK_KEY_Tab || key == GDK_KEY_ISO_Left_Tab)
        osd_wake(((ImageViewer *)base)->osd);
    if (is_button_key(key, state))
        return false;
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++)
        if (key == keys[i].key && state == keys[i].mods) {
            image_act((ImageViewer *)base, keys[i].act);
            return true;
        }
    if (key == GDK_KEY_Escape && !state) {
        if (main_window_is_fullscreen())
            image_act((ImageViewer *)base, "fullscreen");
        else
            move((ImageViewer *)base, 0);
        return true;
    }
    return false;
}

static void image_close(Viewer *base)
{
    move((ImageViewer *)base, 0);
}

static void image_stop(Viewer *base)
{
    ImageViewer *v = (ImageViewer *)base;
    stop_frames(v);
    g_clear_handle_id(&v->slide_timer, g_source_remove);
}

static void image_free(Viewer *base)
{
    ImageViewer *v = (ImageViewer *)base;
    osd_free(v->osd);
    g_hash_table_unref(v->pictures);
    g_ptr_array_unref(v->list);
    g_free(v);
}

Viewer *image_viewer_new(Explorer *ex, const char *path)
{
    ImageViewer *v = g_new0(ImageViewer, 1);
    viewer_base_init(&v->base, ex, path);
    v->base.close = image_close;
    v->base.key = image_key;
    v->base.early_keys = true;
    v->base.stop = image_stop;
    v->base.free = image_free;
    v->pictures = g_hash_table_new_full(g_str_hash, g_str_equal, NULL,
                                        picture_forget);
    v->list = explorer_playlist(ex, FILE_IMAGE);
    for (v->at = 0; v->at < v->list->len; v->at++)
        if (g_str_equal(v->list->pdata[v->at], path))
            break;
    if (v->at == v->list->len)      /* opened "as an image" */
        g_ptr_array_add(v->list, g_strdup(path));

    GtkWidget *overlay = gtk_overlay_new(), *names = vbox(0), *end, *first;
    v->base.page = overlay;
    gtk_widget_add_css_class(overlay, "stage");
    v->stage = g_object_new(TF_TYPE_STAGE, NULL);
    gtk_widget_set_focusable(GTK_WIDGET(v->stage), TRUE);
    v->base.content = GTK_WIDGET(v->stage);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(v->stage));

    v->title = label_new("", "heading");
    v->count = label_new("", "caption");
    gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(names, 6);
    box_add(names, v->title, v->count, NULL);
    first = act_button(v, ICON("back"), "Back to the files", "leave");
    GtkWidget *bar = toolbar_new(first, names, &end);
    v->save = act_button(v, ICON("save"), "Save it turned like this", "save");
    v->slides = act_button(v, ICON("slideshow"), "Slide show", "slides");
    gtk_widget_set_visible(v->slides, v->list->len > 1);
    box_add(end, v->save,
            act_button(v, ICON("rotate-left"), "Turn left", "left"),
            act_button(v, ICON("rotate-right"), "Turn right", "right"),
            act_button(v, ICON("zoom-out"), "Smaller", "zoom-out"),
            act_button(v, ICON("fit"), "Whole picture", "fit"),
            act_button(v, ICON("zoom-in"), "Larger", "zoom-in"), v->slides, NULL);
    if (!vault_read_only(v->base.vault))
        gtk_box_append(GTK_BOX(end), act_button(v, ICON("delete"), "Delete", "delete"));
    gtk_box_append(GTK_BOX(end),
                   act_button(v, ICON("fullscreen"), "Full screen", "fullscreen"));

    v->spinner = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(v->spinner));
    gtk_widget_set_size_request(v->spinner, 36, 36);
    gtk_widget_set_halign(v->spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(v->spinner, FALSE);
    v->problem = wrapped_label("", "dim");
    gtk_widget_set_halign(v->problem, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->problem, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->spinner);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->problem);

    v->osd = osd_new(GTK_OVERLAY(overlay), HIDE_SECONDS);
    osd_add(v->osd, bar, GTK_ALIGN_FILL, GTK_ALIGN_START);
    if (v->list->len > 1) {
        GtkWidget *l = act_button(v, ICON("back"), "Previous", "previous");
        GtkWidget *r = act_button(v, ICON("forward"), "Next", "next");
        gtk_widget_add_css_class(l, "side");
        gtk_widget_add_css_class(r, "side");
        osd_add(v->osd, l, GTK_ALIGN_START, GTK_ALIGN_CENTER);
        osd_add(v->osd, r, GTK_ALIGN_END, GTK_ALIGN_CENTER);
    }
    osd_set_hiding(v->osd, main_window_is_fullscreen());
    show_picture(v);
    return &v->base;
}

G_GNUC_END_IGNORE_DEPRECATIONS
