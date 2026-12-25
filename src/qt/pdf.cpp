/* TuxFS - reading PDF files.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * app/pdf.c knows what is in them. */
#include <cmath>

#include "ui.h"

#define MAX_PIXELS  24e6            /* per page; beyond that it gets blurred */
#define GAP         14
#define NEAR_BY     2               /* pages drawn before and after the visible */
#define INCH        96.0            /* pixels, at 100 % */

/* ======================================================================== */
/* The pages, one below the other                                            */
/* ======================================================================== */

/* It draws them itself. A document can have thousands, but few of them can be seen. */
class PdfView : public QAbstractScrollArea {
public:
    PdfView(Pdf *file, Func moved);             /* takes over file */
    ~PdfView() override { pdf_free(pdf); }
    void opened();
    void drawn(int page, GBytes *pixels, int w, int h, int stride);
    void setFound(int page, GArray *boxes) { setBoxes(&found, page, boxes); }
    void setChosen(int page, GArray *boxes) { setBoxes(&chosen, page, boxes); }
    void showHit();
    void zoomBy(double factor);
    void fitWidth();
    void goTo(int page);
    void scrollBy(double screens);
    void scrollLines(int n) { scrollY(verticalScrollBar()->value() + n * 60); }
    void chooseAll();
    void forgetHit() { hit_page = -1; }
    int  shown() const { return now; }
    int  percent() const { return int(std::round(zoom * 100)); }
    bool hasChosen() const { return from.page >= 0; }
    Pdf *const pdf;
    int  pages = 0;                             /* 0 until it is open */
protected:
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void scrollContentsBy(int, int) override;
    void wheelEvent(QWheelEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
private:
    typedef QHash<int, QList<PdfBox>> Boxes;    /* per page */
    void setBoxes(Boxes *of, int page, GArray *boxes);
    void scrollY(double y) { verticalScrollBar()->setValue(int(std::round(y))); }
    int  pageAt(double y) const;                /* y: from the top of all */
    QRect place(int page) const;                /* in the viewport */
    void layOut();
    void relayout();
    void lookAround();
    PdfSpot spotAt(const QPoint &at) const;
    void press(const QPoint &at, int times);
    void choose();
    void pull();
    const Func    moved;                        /* another page, size or choice */
    Boxes         found, chosen;                /* what is marked */
    QList<double> top;                          /* of the pages; one more for the end */
    QList<QSize>  size;
    int           widest = 0;
    QHash<int, QImage> pictures;
    double        zoom = 1;
    bool          fit = true;                   /* to the width */
    int           now = 0;                      /* the page that is shown */
    int           hit_page = -1, hit = -1;
    PdfSpot       from = {-1, 0, 0}, to = {-1, 0, 0};       /* the selected text */
    bool          pressed = false;              /* nothing is selected by that yet */
    PdfStyle      style_of = PDF_LETTERS;
    int           clicks = 0;
    QElapsedTimer last_click;
    QPoint        pressed_at, pointer;
    QTimer        puller;                       /* selecting beyond the edge */
};

PdfView::PdfView(Pdf *file, Func func) : pdf(file), moved(std::move(func))
{
    setFrameShape(NoFrame);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
    puller.setInterval(40);
    connect(&puller, &QTimer::timeout, this, [this] { pull(); });
}

/* ---- where they are -------------------------------------------------------------------- */

int PdfView::pageAt(double y) const
{
    const auto it = std::upper_bound(top.begin(), top.end() - 1, y);
    return qMax(0, int(it - top.begin()) - 1);  /* the last one that starts above y */
}

QRect PdfView::place(int page) const
{
    const int room = qMax(viewport()->width(), widest + 2 * GAP);
    return QRect((room - size[page].width()) / 2 - horizontalScrollBar()->value(),
                 int(top[page]) - verticalScrollBar()->value(), size[page].width(),
                 size[page].height());
}

void PdfView::layOut()
{
    double y = GAP, w, h, most = 1;
    if (!pages)
        return;
    for (int i = 0; fit && i < pages; i++) {
        pdf_size(pdf, i, &w, &h);
        most = qMax(most, w * INCH / 72);
    }
    if (fit)
        zoom = qBound(0.1, (viewport()->width() - 2 * GAP) / most, 1.6);
    widest = 0;
    for (int i = 0; i < pages; i++) {
        pdf_size(pdf, i, &w, &h);
        size[i] = QSize(qMax(1, int(std::round(w * INCH / 72 * zoom))),
                        qMax(1, int(std::round(h * INCH / 72 * zoom))));
        widest = qMax(widest, size[i].width());
        top[i] = y;
        y += size[i].height() + GAP;
    }
    top[pages] = y;
    verticalScrollBar()->setRange(0, qMax(0, int(y) - viewport()->height()));
    verticalScrollBar()->setPageStep(viewport()->height());
    verticalScrollBar()->setSingleStep(40);
    horizontalScrollBar()->setRange(0, qMax(0, widest + 2 * GAP - viewport()->width()));
    horizontalScrollBar()->setPageStep(viewport()->width());
    horizontalScrollBar()->setSingleStep(40);
}

/* What is in the middle stays there while everything moves. */
void PdfView::relayout()
{
    const double half = viewport()->height() / 2.0, y = verticalScrollBar()->value() + half;
    if (!pages)
        return;
    const int page = pageAt(y);
    const double part = (y - top[page]) / qMax(1, size[page].height());
    const bool at_start = !verticalScrollBar()->value();
    layOut();
    if (!at_start)
        scrollY(top[page] + part * size[page].height() - half);
    horizontalScrollBar()->setValue(horizontalScrollBar()->maximum() / 2);
    viewport()->update();
    lookAround();
    moved();
}

void PdfView::opened()
{
    pages = pdf_pages(pdf);
    top.resize(pages + 1);
    size.resize(pages);
    layOut();
    viewport()->update();
    lookAround();
    moved();
}

/* Has the pages that can be seen, or soon could be, drawn in the right size. */
void PdfView::lookAround()
{
    const double y = verticalScrollBar()->value(), high = viewport()->height();
    const double k = devicePixelRatioF();
    if (!pages)
        return;
    const int first = pageAt(y), last = pageAt(y + high), before = now;
    now = pageAt(y + high / 3);
    for (int i : pictures.keys())
        if (i < first - NEAR_BY || i > last + NEAR_BY) {
            pictures.remove(i);
            pdf_forget(pdf, i);
        }
    for (int i = qMax(0, first - NEAR_BY); i <= qMin(pages - 1, last + NEAR_BY); i++) {
        const double pixels = double(size[i].width()) * size[i].height() * k * k;
        const double less = pixels > MAX_PIXELS ? std::sqrt(MAX_PIXELS / pixels) : 1;
        if (!pictures.contains(i))
            pictures[i] = QImage();             /* it is on its way */
        pdf_draw(pdf, i, zoom * INCH / 72 * k * less);
    }
    pdf_marks(pdf, first, last);
    if (now != before)
        moved();
}

void PdfView::scrollContentsBy(int, int)
{
    viewport()->update();
    lookAround();
}

void PdfView::resizeEvent(QResizeEvent *)
{
    if (fit)
        relayout();
    else
        layOut();
    lookAround();
}

void PdfView::zoomBy(double factor)
{
    fit = false;
    zoom = qBound(0.1, zoom * factor, 8.0);
    relayout();
}

void PdfView::fitWidth()
{
    fit = true;
    relayout();
}

void PdfView::goTo(int page)
{
    if (pages)
        scrollY(top[qBound(0, page, pages - 1)] - GAP / 2.0);
}

void PdfView::scrollBy(double screens)
{
    scrollY(verticalScrollBar()->value() + screens * viewport()->height());
}

void PdfView::wheelEvent(QWheelEvent *e)
{
    if (!(e->modifiers() & Qt::ControlModifier)) {
        QAbstractScrollArea::wheelEvent(e);
        return;
    }
    zoomBy(std::pow(1.15, e->angleDelta().y() / 120.0));
    e->accept();
}

/* ---- drawing --------------------------------------------------------------------------- */

void PdfView::drawn(int page, GBytes *pixels, int w, int h, int stride)
{
    if (!pictures.contains(page))
        return;
    pictures[page] = image_from(g_bytes_ref(pixels), w, h, stride, QImage::Format_RGB32);
    viewport()->update(place(page));
}

void PdfView::setBoxes(Boxes *of, int page, GArray *boxes)
{
    if (boxes) {
        const auto *all = (const PdfBox *)(void *)boxes->data;
        (*of)[page] = QList<PdfBox>(all, all + boxes->len);
        g_array_unref(boxes);
    } else {
        of->remove(page);
    }
    viewport()->update(place(page));
}

void PdfView::paintEvent(QPaintEvent *e)
{
    static const QColor marked(255, 217, 26, 102), here(255, 115, 0, 128);
    QPainter p(viewport());
    QColor select = palette().color(QPalette::Highlight);
    select.setAlpha(90);
    p.fillRect(e->rect(), dimmed(palette().color(QPalette::Window),
                                 palette().color(QPalette::Dark)));
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const int above = verticalScrollBar()->value();
    for (int i = pages ? pageAt(above + e->rect().top()) : 0;
         i < pages && top[i] - above <= e->rect().bottom(); i++) {
        const QRect r = place(i);
        const QImage picture = pictures.value(i);
        const double point = zoom * INCH / 72;
        const auto draw = [&](const QList<PdfBox> &boxes, const QColor &colour, int special) {
            for (int k = 0; k < boxes.size(); k++) {
                const PdfBox &b = boxes[k];
                p.fillRect(QRectF(r.x() + b.x * point, r.y() + b.y * point, b.width * point,
                                  b.height * point), k == special ? here : colour);
            }
        };
        if (picture.isNull())
            p.fillRect(r, Qt::white);
        else
            p.drawImage(r, picture);
        draw(found.value(i), marked, i == hit_page ? hit : -1);
        draw(chosen.value(i), select, -1);
    }
}

void PdfView::showHit()
{
    int page, index;
    PdfBox b;
    if (!pdf_hit(pdf, &page, &index, &b) || (page == hit_page && index == hit))
        return;
    hit_page = page;
    hit = index;
    const double point = zoom * INCH / 72, y = top[page] + b.y * point;
    const double above = verticalScrollBar()->value(), high = viewport()->height();
    if (y < above + 20 || y + b.height * point > above + high - 20)
        scrollY(y - high / 3);
    horizontalScrollBar()->setValue(int(GAP + b.x * point - viewport()->width() / 3.0));
    viewport()->update();
}

/* ---- selecting text -------------------------------------------------------------------- */

PdfSpot PdfView::spotAt(const QPoint &at) const
{
    const int page = pageAt(at.y() + verticalScrollBar()->value());
    const QPoint p = at - place(page).topLeft();
    const double point = zoom * INCH / 72;
    double w, h;
    pdf_size(pdf, page, &w, &h);
    return PdfSpot{page, qBound(0.0, p.x() / point, w), qBound(0.0, p.y() / point, h)};
}

void PdfView::choose()
{
    const double y = verticalScrollBar()->value();
    pdf_select(pdf, from, to, style_of, pageAt(y), pageAt(y + viewport()->height()));
    moved();
}

void PdfView::chooseAll()
{
    if (!pages)
        return;
    style_of = PDF_LETTERS;
    from = PdfSpot{0, 0, 0};
    to.page = pages - 1;
    pdf_size(pdf, to.page, &to.x, &to.y);
    choose();
}

/* Once: by letters, twice: a word, three times: a line. */
void PdfView::press(const QPoint &at, int times)
{
    if (!pages)
        return;
    clicks = times;
    last_click.start();
    pressed_at = pointer = at;
    pressed = true;
    style_of = PdfStyle(qMin(times, 3) - 1);
    from = to = spotAt(at);
    if (times == 1)
        from.page = -1;                         /* nothing yet; see mouseMoveEvent() */
    choose();
}

void PdfView::mousePressEvent(QMouseEvent *e)
{
    const QPoint at = e->position().toPoint();
    const bool again = clicks == 2 && (at - pressed_at).manhattanLength() < 8 &&
                       last_click.elapsed() < QApplication::doubleClickInterval();
    if (e->button() == Qt::LeftButton)
        press(at, again ? 3 : 1);
    else
        e->ignore();
}

void PdfView::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton)
        press(e->position().toPoint(), 2);
}

void PdfView::mouseMoveEvent(QMouseEvent *e)
{
    pointer = e->position().toPoint();
    if (!pressed || !(e->buttons() & Qt::LeftButton) ||
        (from.page < 0 && (pointer - pressed_at).manhattanLength() < 4))
        return;
    if (from.page < 0)
        from = spotAt(pressed_at);
    to = spotAt(pointer);
    choose();
    /* In a window that fills the screen, the pointer could not get beyond its edge. */
    const int margin = 24;
    if (pointer.y() < margin || pointer.y() > viewport()->height() - margin)
        puller.start();
    else
        puller.stop();
}

void PdfView::mouseReleaseEvent(QMouseEvent *)
{
    pressed = false;
    puller.stop();
}

void PdfView::pull()
{
    const int margin = 24, below = pointer.y() - viewport()->height() + margin;
    const int by = pointer.y() < margin ? pointer.y() - margin : qMax(0, below);
    const int before = verticalScrollBar()->value();
    scrollY(before + qBound(-80, by, 80));
    pressed_at.ry() -= verticalScrollBar()->value() - before;
    to = spotAt(pointer);
    choose();
}

/* ======================================================================== */
/* The viewer                                                                */
/* ======================================================================== */

class PdfPage : public Viewer {
public:
    PdfPage(FolderPage *from, const char *path);
    void takeFocus() override { view->setFocus(); }
    bool can(Command what) const override;
    void run(Command what) override;
    bool searching() const override { return find_bar->isVisibleTo(this); }
    bool escape() override;
protected:
    void resizeEvent(QResizeEvent *e) override;
private:
    void makeBar();
    void opened(const char *problem, bool wants_password);
    void askPassword(const char *problem);
    void showPlace();
    void find(const QString &text, int step);
    void hitChanged();
    PdfView   *view;
    FindBar   *find_bar;
    QLineEdit *number;
    QLabel    *count, *percent;
    Spinner   *spinner;
};

PdfPage::PdfPage(FolderPage *files, const char *p) : Viewer(files, FILE_PDF, p)
{
    static const PdfFuncs funcs = {
        [](const char *problem, bool wants_password, gpointer page) {
            ((PdfPage *)page)->opened(problem, wants_password);
        },
        [](int i, double, GBytes *pixels, int w, int h, int stride, gpointer page) {
            ((PdfPage *)page)->view->drawn(i, pixels, w, h, stride);
        },
        [](int i, GArray *boxes, gpointer page) {
            ((PdfPage *)page)->view->setFound(i, boxes);
        },
        [](int i, GArray *boxes, gpointer page) {
            ((PdfPage *)page)->view->setChosen(i, boxes);
        },
        [](gpointer page) { ((PdfPage *)page)->hitChanged(); },
        [](const char *text, gpointer page) {
            copy_secret(QString::fromUtf8(text), ((PdfPage *)page)->vault, 0);
        }};
    auto *all = new QVBoxLayout(this);
    view = new PdfView(pdf_new(vault, p, &funcs, this), [this] { showPlace(); });
    view->setAccessibleName(title());
    find_bar = new FindBar("Find in this document", view,
                           [this](const QString &text, int step) { find(text, step); });
    spinner = new Spinner(32, view);
    makeBar();
    all->setContentsMargins(0, 0, 0, 0);
    all->setSpacing(0);
    all->addWidget(bar);
    all->addWidget(find_bar);
    all->addWidget(view, 1);
    pdf_open(view->pdf, nullptr);
}

void PdfPage::makeBar()
{
    auto *gap = new QWidget;
    number = new QLineEdit;
    count = text_label({}, true);
    percent = text_label({}, true);
    gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    number->setFixedWidth(9 * fontMetrics().averageCharWidth());
    number->setAlignment(Qt::AlignCenter);
    number->setValidator(new QIntValidator(1, 999999, number));
    number->setAccessibleName("Page");
    number->setToolTip("Page");
    connect(number, &QLineEdit::returnPressed, this, [this] {
        const int to = number->text().toInt();
        view->setFocus();
        view->goTo(to - 1);
        showPlace();
    });
    count->setWordWrap(false);
    count->setContentsMargins(6, 0, 6, 0);
    percent->setWordWrap(false);
    percent->setAlignment(Qt::AlignCenter);
    percent->setMinimumWidth(fontMetrics().horizontalAdvance("888 %") + 8);
    bar->addWidget(number);
    bar->addWidget(count);
    bar->addWidget(gap);
    bar->addAction(act("zoom-out", "Smaller", "-", [this] { view->zoomBy(1 / 1.2); }));
    bar->addWidget(percent);
    bar->addActions({act("zoom-in", "Larger", "+ =", [this] { view->zoomBy(1.2); }),
                     act("zoom-fit-width", "Fit the width", "0", [this] { view->fitWidth(); }),
                     act("fullscreen", "Full screen", "F", [] { win->toggleFullScreen(); })});
    if (bar->actions().value(6) && bar->actions()[6]->icon().isNull())
        bar->actions()[6]->setIcon(::icon("fit"));
    act("", "Previous page", "Left", [this] { view->goTo(view->shown() - 1); });
    act("", "Next page", "Right", [this] { view->goTo(view->shown() + 1); });
    act("", "First page", "Home", [this] { view->goTo(0); });
    act("", "Last page", "End", [this] { view->goTo(view->pages - 1); });
    act("", "Up", "Up", [this] { view->scrollLines(-1); });
    act("", "Down", "Down", [this] { view->scrollLines(1); });
    act("", "Up by a screen", "PgUp Shift+Space", [this] { view->scrollBy(-0.9); });
    act("", "Down by a screen", "PgDown Space", [this] { view->scrollBy(0.9); });
    keys_for_buttons(bar);
    bar->setEnabled(false);
}

void PdfPage::showPlace()
{
    if (!number->hasFocus())
        number->setText(QString::number(view->shown() + 1));
    percent->setText(QStringLiteral("%1 %").arg(view->percent()));
    if (win->current() == this)
        win->showCurrent();
}

void PdfPage::resizeEvent(QResizeEvent *e)
{
    Viewer::resizeEvent(e);
    spinner->move(view->rect().center() - spinner->rect().center());
}

/* ---- opening --------------------------------------------------------------------------- */

void PdfPage::askPassword(const char *problem)
{
    auto *field = new PasswordEdit;
    auto *d = new Dialog("This PDF has a password of its own", QString::fromUtf8(problem),
                         {"Cancel", "Open"}, [this, field](int response) {
                             if (response != 1) {
                                 leave();
                                 return;
                             }
                             spinner->show();
                             pdf_open(view->pdf, Secret(field));
                         });
    field->setAccessibleName("Password of the PDF");
    d->belongTo(this);
    d->add(field);
    field->setFocus();
    d->open();
}

void PdfPage::opened(const char *problem, bool wants_password)
{
    spinner->hide();
    if (wants_password) {
        askPassword(problem);
    } else if (problem) {
        ask(this, "This PDF cannot be shown", QString::fromUtf8(problem), {"OK"}, Dialog::Plain,
            [this](int) { leave(); });
    } else {
        view->opened();
        count->setText(QStringLiteral("of %1").arg(view->pages));
        bar->setEnabled(true);
    }
}

/* ---- finding --------------------------------------------------------------------------- */

void PdfPage::hitChanged()
{
    find_bar->say(take(pdf_find_status(view->pdf)));
    view->showHit();
}

void PdfPage::find(const QString &text, int step)
{
    if (!view->pages)
        return;
    if (step) {
        pdf_find_step(view->pdf, step);
        return;
    }
    view->forgetHit();
    pdf_find(view->pdf, text.toUtf8(), view->shown());
    find_bar->say(take(pdf_find_status(view->pdf)));
}

bool PdfPage::escape()
{
    if (number->hasFocus())
        view->setFocus();
    else if (searching())
        find_bar->close();
    else
        return false;
    return true;
}

/* ---- what the window asks -------------------------------------------------------------- */

bool PdfPage::can(Command what) const
{
    switch (what) {
    case FIND:
    case FIND_NEXT:
    case FIND_PREVIOUS:
    case SELECT_ALL:
    case LARGER:
    case SMALLER:
    case USUAL_SIZE:
        return view->pages;
    case COPY:
        return view->hasChosen();
    default:
        return Viewer::can(what);
    }
}

void PdfPage::run(Command what)
{
    switch (what) {
    case FIND:
        find_bar->toggle();
        break;
    case FIND_NEXT:
    case FIND_PREVIOUS:
        find_bar->step(what == FIND_NEXT ? 1 : -1);
        break;
    case SELECT_ALL:
        view->chooseAll();
        break;
    case COPY:
        pdf_copy(view->pdf);
        break;
    case LARGER:
        view->zoomBy(1.2);
        break;
    case SMALLER:
        view->zoomBy(1 / 1.2);
        break;
    case USUAL_SIZE:
        view->fitWidth();
        break;
    default:
        Viewer::run(what);
    }
}

Page *pdf_page(FolderPage *from, const char *path)
{
    return new PdfPage(from, path);
}
