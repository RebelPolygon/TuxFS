/* TuxFS - looking at pictures.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Like DroidFS's viewer: zoom, turning (and keeping it turned), the next and the previous
 * picture, a slide show, deleting. */
#include <cmath>

#include "ui.h"

#define MAX_FILE        (512 << 20)
#define MAX_SIDE        8192        /* pixels */
/* Most kinds of pictures are decoded at their full size, whatever is needed. Of those above
 * LARGE, only one at a time is. A pixel takes 4 bytes. */
#define LARGE           (16 << 20)
#define MOST            (400 << 20)
#define MOST_PREVIEW    (100 << 20)
#define SLIDE_SECONDS   4

/* ======================================================================== */
/* Decoding, also in threads                                                 */
/* ======================================================================== */

struct Decoded {
    QImage  image;
    QString problem;
    bool    too_large = false, moves = false;
};

/* side: larger ones are scaled down to this, 0 for none. most: pixels before that */
static Decoded decode(GBytes *file, int side, qint64 most)
{
    static QMutex one_large;
    Decoded d;
    gsize n;
    const char *p = (const char *)g_bytes_get_data(file, &n);
    QByteArray bytes = QByteArray::fromRawData(p, qsizetype(n));
    QBuffer in(&bytes);
    in.open(QIODevice::ReadOnly);
    QImageReader::setAllocationLimit(int((qint64(MOST) * 4) >> 20));
    QImageReader r(&in);
    r.setAutoTransform(true);
    const QSize size = r.size();
    const qint64 pixels = qint64(size.width()) * size.height();
    const bool scales = jpeg_scales(file);
    if (!scales && n > 2 && !memcmp(p, "\xff\xd8", 2))
        most /= 2;                  /* it takes twice as much for each pixel */
    if (!scales && size.isValid() && pixels > most) {
        d.too_large = true;
        d.problem = "This picture is too large to be shown here.";
        return d;
    }
    const bool alone = !scales && (!size.isValid() || pixels > LARGE);
    if (side && size.isValid() && qMax(size.width(), size.height()) > side)
        r.setScaledSize(size.scaled(side, side, Qt::KeepAspectRatio).expandedTo({1, 1}));
    if (alone)
        one_large.lock();
    d.image = r.read();
    if (alone)
        one_large.unlock();
    if (d.image.isNull())
        d.problem = picture_problem(file) ? picture_problem(file)
                                          : "There is no picture in this file";
    else if (side && qMax(d.image.width(), d.image.height()) > side)
        d.image = d.image.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    d.moves = r.supportsAnimation() && r.imageCount() != 1;
    return d;
}

/* As the screen wants it. */
static QImage for_screen(QImage i)
{
    if (i.colorSpace().isValid() && i.colorSpace() != QColorSpace(QColorSpace::SRgb))
        i.convertToColorSpace(QColorSpace(QColorSpace::SRgb));
    return i.convertToFormat(i.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
                                                 : QImage::Format_RGB32);
}

QImage image_from(GBytes *pixels, int w, int h, int stride, QImage::Format format)
{
    return QImage((const uchar *)g_bytes_get_data(pixels, nullptr), w, h, stride, format,
                  [](void *b) { g_bytes_unref((GBytes *)b); }, pixels);
}

QImage image_decode(GBytes *data, int size)
{
    return for_screen(decode(data, size, MOST_PREVIEW).image);
}

/* The shared part knows films, and kinds of pictures that Qt may lack, such as HEIC. */
static QImage other_decoder(Vault *v, const char *path, int size)
{
    int w, h;
    GBytes *pixels = player_still(v, path, &w, &h);
    if (!pixels)
        return {};
    const QImage i = image_from(pixels, w, h, w * 4, QImage::Format_RGBA8888);
    return for_screen(size && qMax(w, h) > size
                          ? i.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                          : i);
}

gpointer front_thumbnail(Vault *v, const char *path, FileKind kind, int size)
{
    g_autoptr(GBytes) data = nullptr;
    QImage i;
    if (kind != FILE_VIDEO) {
        if (vault_load(v, path, 64 << 20, &data))
            return nullptr;
        const Decoded d = decode(data, size, MOST_PREVIEW);
        if (d.too_large)
            return nullptr;
        i = for_screen(d.image);
    }
    if (i.isNull())
        i = other_decoder(v, path, size);
    return i.isNull() ? nullptr : new QImage(i);
}

void front_thumbnail_free(gpointer thumb)
{
    delete (QImage *)thumb;
}

/* The colour profile of a PNG file. As it is there: Qt does not understand all of them. */
static QByteArray profile_chunk(const char *png, gsize size)
{
    guint32 n;
    for (gsize at = 8; at + 12 <= size; at += n + 12) {
        n = qFromBigEndian<guint32>(png + at);
        if (n > size - at - 12 || !memcmp(png + at + 4, "IDAT", 4))
            break;
        if (!memcmp(png + at + 4, "iCCP", 4))
            return QByteArray(png + at, qsizetype(n) + 12);
    }
    return {};
}

GBytes *front_turned_png(GBytes *file, int quarters, GError **error)
{
    gsize n;
    const char *p = (const char *)g_bytes_get_data(file, &n);
    const Decoded d = decode(file, 0, MOST);
    QImage i = d.image.transformed(QTransform().rotate(90 * quarters));
    QByteArray out;
    QBuffer to(&out);
    i.setColorSpace(QColorSpace());
    if (i.isNull() || !i.save(&to, "PNG")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            d.problem.isEmpty() ? "It could not be written as PNG."
                                                : d.problem.toUtf8().constData());
        return nullptr;
    }
    out.insert(8 + 25, profile_chunk(p, n));    /* after the header */
    return g_bytes_new(out.constData(), gsize(out.size()));
}

/* ======================================================================== */
/* The widget that shows a picture                                           */
/* ======================================================================== */

class ImageStage : public QWidget {
public:
    /* The picture, and smaller ones, each half as large as the one before. */
    void set(const QList<QImage> &all, bool keep_view);
    bool isEmpty() const { return levels.isEmpty(); }
    void turn(int by);
    void whole();
    void zoomBy(double factor) { zoomTo(scale * factor, rect().toRectF().center()); }
    void realSize() { zoomTo(1 / devicePixelRatioF(), rect().toRectF().center()); }
    int  quarters = 0;              /* turns to the right */
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *) override { unsetCursor(); }
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    bool event(QEvent *e) override;
private:
    QSizeF extent() const;          /* at 100 %, after turning */
    void settle();
    void zoomTo(double zoom, QPointF at);
    QList<QImage> levels;
    bool    fit = true;             /* all of it, whatever the size */
    double  scale = 1;              /* of our pixels per pixel of the picture */
    QPointF middle;                 /* what of the picture is there */
    QPointF grabbed;
};

QSizeF ImageStage::extent() const
{
    const QSizeF s = levels.isEmpty() ? QSizeF() : QSizeF(levels[0].size());
    return quarters & 1 ? s.transposed() : s;
}

void ImageStage::set(const QList<QImage> &all, bool keep_view)
{
    levels = all;
    if (!keep_view) {
        quarters = 0;
        fit = true;
        grabGesture(Qt::PinchGesture);
    }
    update();
}

void ImageStage::turn(int by)
{
    quarters = (quarters + by + 4) & 3;
    fit = true;
    update();
}

void ImageStage::whole()
{
    fit = true;
    update();
}

void ImageStage::settle()
{
    const QSizeF s = extent();
    if (s.isEmpty())
        return;
    if (fit)                        /* but small ones are not blown up */
        scale = qMin(1 / devicePixelRatioF(),
                     qMin(width() / s.width(), height() / s.height()));
    /* No empty space beyond the edge that could be avoided. */
    const double hw = width() / 2.0 / scale, hh = height() / 2.0 / scale;
    middle.setX(s.width() <= 2 * hw ? s.width() / 2
                                    : qBound(hw, middle.x(), s.width() - hw));
    middle.setY(s.height() <= 2 * hh ? s.height() / 2
                                     : qBound(hh, middle.y(), s.height() - hh));
}

/* What is at this place stays there. */
void ImageStage::zoomTo(double zoom, QPointF at)
{
    const QPointF from = at - rect().toRectF().center();
    const QSizeF s = extent();
    if (s.isEmpty())
        return;
    settle();
    const double least = qMin(1 / devicePixelRatioF(),
                              qMin(width() / s.width(), height() / s.height()));
    zoom = qMin(zoom, 40.0);
    fit = zoom <= least * 1.001;
    zoom = qMax(zoom, least);
    middle += from / scale - from / zoom;
    scale = zoom;
    update();
}

void ImageStage::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const bool full = window()->isFullScreen();
    p.fillRect(rect(), full ? QColor(Qt::black) : palette().color(QPalette::Window));
    if (levels.isEmpty())
        return;
    settle();
    const double k = devicePixelRatioF(), device = scale * k;
    const QSizeF turned = extent() * scale, s = QSizeF(levels[0].size()) * scale;
    const auto sharp = [k](double x) { return std::round(x * k) / k; };
    const double x = sharp(width() / 2.0 - middle.x() * scale);
    const double y = sharp(height() / 2.0 - middle.y() * scale);
    int level = 0;
    while (level + 1 < levels.size() && device * (2 << level) <= 1)
        level++;
    p.setRenderHint(QPainter::SmoothPixmapTransform, device < 4);
    p.translate(x + (quarters == 1 || quarters == 2 ? turned.width() : 0),
                y + (quarters == 2 || quarters == 3 ? turned.height() : 0));
    p.rotate(90 * quarters);
    p.drawImage(QRectF(QPointF(), s), levels[level]);
}

void ImageStage::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton) {
        e->ignore();
        return;
    }
    grabbed = e->position();
    if (!fit)
        setCursor(Qt::ClosedHandCursor);
}

void ImageStage::mouseMoveEvent(QMouseEvent *e)
{
    if (!(e->buttons() & Qt::LeftButton))
        return;
    middle -= (e->position() - grabbed) / scale;
    grabbed = e->position();
    update();
}

void ImageStage::mouseDoubleClickEvent(QMouseEvent *e)
{
    const double real = 1 / devicePixelRatioF();
    if (fit)                        /* small pictures get larger instead */
        zoomTo(scale < real * 0.95 ? real : real * 3, e->position());
    else
        whole();
}

void ImageStage::wheelEvent(QWheelEvent *e)
{
    const int turned = e->angleDelta().y();
    const bool touchpad = !e->pixelDelta().isNull() && turned % 120;
    if (touchpad && !(e->modifiers() & Qt::ControlModifier)) {
        middle -= QPointF(e->pixelDelta()) / scale;
        update();
    } else {
        zoomTo(scale * std::pow(1.25, turned / 120.0), e->position());
    }
    e->accept();
}

/* Two fingers, on a touchpad or on the screen. */
bool ImageStage::event(QEvent *e)
{
    if (e->type() == QEvent::NativeGesture) {
        const auto *g = static_cast<QNativeGestureEvent *>(e);
        if (g->gestureType() == Qt::ZoomNativeGesture)
            zoomTo(scale * (1 + g->value()), g->position());
        return true;
    }
    if (e->type() == QEvent::Gesture) {
        auto *g = static_cast<QGestureEvent *>(e);
        if (auto *pinch = static_cast<QPinchGesture *>(g->gesture(Qt::PinchGesture)))
            zoomTo(scale * pinch->scaleFactor(), mapFromGlobal(pinch->hotSpot()));
        return true;
    }
    return QWidget::event(e);
}

/* ======================================================================== */
/* The viewer                                                                */
/* ======================================================================== */

/* One that is loaded or being loaded. */
struct Picture {
    ~Picture() { if (moving) g_bytes_unref(moving); }
    bool          ready = false;
    bool          can_turn = false;             /* and keep it that way */
    QList<QImage> levels;                       /* see ImageStage::set() */
    GBytes       *moving = nullptr;             /* the file, if it has several pictures */
    QString       problem;
};

/* A picture that moves. */
struct Movie {
    explicit Movie(GBytes *file) : bytes(g_bytes_ref(file))
    {
        gsize n;
        const char *p = (const char *)g_bytes_get_data(file, &n);
        data = QByteArray::fromRawData(p, qsizetype(n));
        in.setBuffer(&data);
        in.open(QIODevice::ReadOnly);
        reader.setDevice(&in);
    }
    ~Movie() { reader.setDevice(nullptr); g_bytes_unref(bytes); }
    GBytes      *bytes;
    QByteArray   data;
    QBuffer      in;
    QImageReader reader;
};

class ImagePage : public StageViewer {
public:
    ImagePage(FolderPage *from, const char *path);
    bool can(Command what) const override;
    void run(Command what) override;
    void leave() override { move(0); }
protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
private:
    std::shared_ptr<Picture> get(const QByteArray &path);
    void show();
    void goTo(int at);
    void move(int step);                        /* 0: leaves the viewer */
    void goOn(int step);
    void turn(int quarters);
    void saveTurned(Func then);
    bool worthSaving() const;
    void nextFrame();
    void slides(bool on);
    void askDelete();
    void remove(const QByteArray &path);
    void showButtons();
    ImageStage       *picture;
    QList<QByteArray> list;
    int               at = 0;
    QHash<QByteArray, std::shared_ptr<Picture>> loaded;     /* this one and those near */
    std::unique_ptr<Movie> movie;
    bool              saving = false;
    QTimer            frames, slide;
    QLabel           *count, *problem;
    Spinner          *spinner;
    QAction          *previous, *next, *keep, *show_slides;
};

ImagePage::ImagePage(FolderPage *files, const char *p)
    : StageViewer(files, FILE_IMAGE, p), picture(new ImageStage), count(new QLabel)
{
    g_autoptr(GPtrArray) others = files->playlist(FILE_IMAGE);
    for (guint i = 0; i < others->len; i++)
        list << (const char *)others->pdata[i];
    at = int(list.indexOf(path));
    if (at < 0) {                   /* opened "as an image" */
        at = int(list.size());
        list << path;
    }
    setStage(picture, bar, true);
    previous = act("back", "Previous", "Left PgUp", [this] { move(-1); });
    next = act("forward", "Next", "Right PgDown", [this] { move(1); });
    bar->addActions({previous, next});
    count->setContentsMargins(6, 0, 6, 0);
    bar->addWidget(count);
    auto *gap = new QWidget;
    gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bar->addWidget(gap);
    keep = act("save", "Save it turned like this", "", [this] { run(SAVE); });
    show_slides = act("slideshow", "Slide show", "Space",
                      [this] { slides(!slide.isActive()); });
    bar->addActions({keep, act("rotate-left", "Turn left", "L", [this] { turn(-1); }),
                     act("rotate-right", "Turn right", "R", [this] { turn(1); }),
                     act("zoom-out", "Smaller", "-", [this] { picture->zoomBy(0.8); }),
                     act("fit", "Whole picture", "0", [this] { picture->whole(); }),
                     act("zoom-in", "Larger", "+ =", [this] { picture->zoomBy(1.25); }),
                     show_slides});
    act("", "Real size", "1", [this] { picture->realSize(); });
    if (!vault_read_only(vault))
        bar->addAction(win->action(REMOVE));
    bar->addAction(act("fullscreen", "Full screen", "F", [] { win->toggleFullScreen(); }));
    keys_for_buttons(bar);

    spinner = new Spinner(36, picture);
    problem = text_label({}, true);
    problem->setParent(picture);
    problem->setAlignment(Qt::AlignCenter);
    problem->setAttribute(Qt::WA_TransparentForMouseEvents);
    frames.setSingleShot(true);
    slide.setInterval(SLIDE_SECONDS * 1000);
    connect(&frames, &QTimer::timeout, this, [this] { nextFrame(); });
    connect(&slide, &QTimer::timeout, this, [this] {
        if (get(path)->ready && !picture->quarters)
            goOn(1);
        guard_activity();
    });
    show();
}

/* ---- loading --------------------------------------------------------------------------- */

static void load(Picture *p, Vault *v, const char *path)
{
    g_autoptr(GBytes) file = nullptr;
    const int r = vault_load(v, path, MAX_FILE, &file);
    if (r) {
        p->problem = QString::fromUtf8(error_advice(r));
        return;
    }
    Decoded d = decode(file, MAX_SIDE, MOST);
    p->can_turn = !d.image.isNull() && picture_can_turn(file);
    if (d.moves && !d.image.isNull())
        p->moving = g_bytes_ref(file);
    QImage i = !d.image.isNull() ? for_screen(d.image)
               : d.too_large     ? QImage() : other_decoder(v, path, MAX_SIDE);
    if (i.isNull())
        p->problem = d.problem;
    for (; !i.isNull(); i = i.scaled(i.size() / 2, Qt::IgnoreAspectRatio,
                                     Qt::SmoothTransformation)) {
        p->levels << i;
        if (qMin(i.width(), i.height()) < 64)
            break;
    }
}

std::shared_ptr<Picture> ImagePage::get(const QByteArray &which)
{
    std::shared_ptr<Picture> &p = loaded[which];
    if (p)
        return p;
    p = std::make_shared<Picture>();
    Vault *v = vault_ref(vault);
    in_background([p = p, v, which] { load(p.get(), v, which); },
                  [p = p, v, which, page = QPointer<ImagePage>(this)] {
                      p->ready = true;
                      vault_unref(v);
                      if (page && page->path == which && page->loaded.value(which) == p)
                          page->show();
                  });
    return p;
}

/* Displays what is at path, once it is loaded. */
void ImagePage::show()
{
    const std::shared_ptr<Picture> p = get(path);
    const int n = int(list.size());
    count->setText(QStringLiteral("%1 of %2").arg(at + 1).arg(n));
    picture->setAccessibleName(title());
    frames.stop();
    movie.reset();
    spinner->setVisible(!p->ready);
    problem->setVisible(p->ready && !p->problem.isEmpty());
    problem->setText(p->problem);
    if (p->ready) {                 /* the one before stays until then */
        picture->set(p->levels, false);
        if (p->moving) {
            movie = std::make_unique<Movie>(p->moving);
            nextFrame();
        }
        /* Have the next one ready, and keep just those around this one. */
        const QByteArray before = list[(at + n - 1) % n], after = list[(at + 1) % n];
        get(after);
        for (const QByteArray &other : loaded.keys())
            if (other != path && other != before && other != after)
                loaded.remove(other);
    }
    showButtons();
}

void ImagePage::nextFrame()
{
    if (!movie || !isVisible())
        return;
    QImage i = movie->reader.read();
    if (i.isNull()) {               /* once more from the start */
        const std::shared_ptr<Picture> p = get(path);
        movie = std::make_unique<Movie>(p->moving);
        i = movie->reader.read();
    }
    if (i.isNull())
        return;
    picture->set({for_screen(i)}, true);
    frames.start(qMax(20, movie->reader.nextImageDelay()));
}

void ImagePage::showButtons()
{
    const bool several = list.size() > 1;
    previous->setEnabled(several);
    next->setEnabled(several);
    show_slides->setEnabled(several);
    keep->setVisible(worthSaving());
    if (win->current() == this)
        win->showCurrent();
}

void ImagePage::resizeEvent(QResizeEvent *e)
{
    StageViewer::resizeEvent(e);
    spinner->move(picture->rect().center() - spinner->rect().center());
    problem->setGeometry(picture->rect().adjusted(20, 20, -20, -20));
}

void ImagePage::showEvent(QShowEvent *e)
{
    StageViewer::showEvent(e);
    if (movie)
        frames.start(20);
}

void ImagePage::hideEvent(QHideEvent *e)
{
    StageViewer::hideEvent(e);
    slides(false);
}

/* ---- going around ---------------------------------------------------------------------- */

void ImagePage::goTo(int to)
{
    at = to;
    path = list[to];
    picture->quarters = 0;
    show();
    win->changed(this);
}

void ImagePage::goOn(int step)
{
    const int n = int(list.size());
    if (step)
        goTo((at + n + step) % n);
    else
        StageViewer::leave();
}

/* Goes elsewhere, but asks first if the picture was turned. */
void ImagePage::move(int step)
{
    if (saving || (step && list.size() < 2))
        return;
    if (!worthSaving()) {
        goOn(step);
        return;
    }
    ask(this, "Keep the picture turned?", "It was turned, but that is not saved yet.",
        {"Cancel", "Don't save", "Save"}, Dialog::Plain, [this, step](int response) {
            if (response == 1) {
                picture->quarters = 0;
                goOn(step);
            } else if (response == 2) {
                saveTurned([this, step] { goOn(step); });
            }
        });
}

/* ---- changing the picture -------------------------------------------------------------- */

void ImagePage::turn(int by)
{
    if (movie || picture->isEmpty() || saving)
        return;
    picture->turn(by);
    showButtons();
}

bool ImagePage::worthSaving() const
{
    const std::shared_ptr<Picture> p = loaded.value(path);
    return picture->quarters && p && p->can_turn && !vault_read_only(vault);
}

void ImagePage::saveTurned(Func then)
{
    struct Turning {
        Vault  *vault;
        GError *error = nullptr;
        bool    ok = false;
    };
    auto t = std::make_shared<Turning>();
    t->vault = vault_ref(vault);
    saving = true;
    spinner->show();
    in_background(
        [t, p = path, quarters = picture->quarters] {
            t->ok = picture_save_turned(t->vault, p, quarters, &t->error);
        },
        [t, then, p = path, page = QPointer<ImagePage>(this)] {
            vault_unref(t->vault);
            if (!t->ok)
                tell("The picture was not saved", t->error->message);
            else
                toast("Saved");
            g_clear_error(&t->error);
            if (!page)
                return;
            page->saving = false;
            page->spinner->hide();
            if (!t->ok)
                return;
            /* The same as what can be seen, but it is read again to be sure. */
            page->loaded.remove(p);
            page->picture->quarters = 0;
            then();
        });
}

void ImagePage::askDelete()
{
    if (vault_read_only(vault))
        return;
    slides(false);
    ask(this, QStringLiteral("Delete “%1”?").arg(title()),
        "There is no trash can in a vault. This cannot be undone.", {"Cancel", "Delete"},
        Dialog::Destructive, [this, p = path](int response) {
            if (response == 1)
                remove(p);
        });
}

void ImagePage::remove(const QByteArray &which)
{
    const int r = vault_unlink(vault, which), i = int(list.indexOf(which));
    if (r) {
        toast("The picture was not deleted: %s", g_strerror(-r));
        return;
    }
    toast("Deleted");
    if (i < 0)
        return;
    list.removeAt(i);
    loaded.remove(which);
    if (list.isEmpty())
        StageViewer::leave();
    else if (i == at)
        goTo(i % int(list.size()));
    else if (i < at)
        at--;
}

void ImagePage::slides(bool on)
{
    if (on == slide.isActive() || (on && list.size() < 2))
        return;
    if (on)
        slide.start();
    else
        slide.stop();
    show_slides->setText(on ? "Stop the slide show" : "Slide show");
    show_slides->setIcon(::icon(on ? "pause" : "slideshow"));
    set_keys(show_slides, "Space");
}

/* ---- what the window asks -------------------------------------------------------------- */

bool ImagePage::can(Command what) const
{
    switch (what) {
    case LARGER:
    case SMALLER:
    case USUAL_SIZE:
        return !picture->isEmpty();
    case REMOVE:
        return !vault_read_only(vault);
    case SAVE:
        return worthSaving() && !saving;
    default:
        return StageViewer::can(what);
    }
}

void ImagePage::run(Command what)
{
    switch (what) {
    case LARGER:
        picture->zoomBy(1.25);
        break;
    case SMALLER:
        picture->zoomBy(0.8);
        break;
    case USUAL_SIZE:
        picture->whole();
        break;
    case REMOVE:
        askDelete();
        break;
    case SAVE:
        saveTurned([this] { show(); });
        break;
    default:
        StageViewer::run(what);
    }
}

Page *image_page(FolderPage *from, const char *path)
{
    return new ImagePage(from, path);
}
