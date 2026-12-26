/* TuxFS - the files of a folder as icons or as a list with details.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "fileview.h"

/* ======================================================================== */
/* The files, sorted                                                         */
/* ======================================================================== */

static bool before(const TfFile *a, const TfFile *b)
{
    int c = tf_file_by_folder(a, b);
    if (c)
        return c < 0;
    c = tf_file_compare(a, b, SortKey(settings.sort_key));
    return settings.sort_descending ? c > 0 : c < 0;
}

FileModel::FileModel(GListModel *from) : source(from)
{
    handler = g_signal_connect(from, "items-changed", G_CALLBACK(itemsChanged), this);
    change(0, 0, int(g_list_model_get_n_items(from)));
}

FileModel::~FileModel()
{
    g_signal_handler_disconnect(source, handler);
    for (TfFile *f : std::as_const(same))
        g_object_unref(f);
}

int FileModel::rowCount(const QModelIndex &) const
{
    return int(files.size());
}

QVariant FileModel::data(const QModelIndex &i, int role) const
{
    const TfFile *f = files.value(i.row());
    if (!f)
        return {};
    if (role == Qt::DisplayRole)
        return QString::fromUtf8(f->shown);
    if (role == Qt::AccessibleDescriptionRole)
        return QStringLiteral("%1, %2").arg(take(tf_file_details(f, true)),
                                            take(format_time(f->mtime / 1000000000)));
    return {};
}

Qt::ItemFlags FileModel::flags(const QModelIndex &i) const
{
    return QAbstractListModel::flags(i) | Qt::ItemIsDragEnabled;
}

int FileModel::rowOf(const TfFile *f) const
{
    return int(files.indexOf(const_cast<TfFile *>(f)));
}

int FileModel::rowOf(const char *path) const
{
    for (int i = 0; path && i < files.size(); i++)
        if (g_str_equal(files[i]->path, path))
            return i;
    return -1;
}

void FileModel::sortAnew()
{
    Q_EMIT layoutAboutToBeChanged();
    const QModelIndexList old = persistentIndexList();
    const QList<TfFile *> then = files;
    std::sort(files.begin(), files.end(), before);
    QModelIndexList now;
    for (const QModelIndex &i : old)
        now << index(rowOf(then[i.row()]));
    changePersistentIndexList(old, now);
    Q_EMIT layoutChanged();
}

void FileModel::itemsChanged(GListModel *, guint pos, guint removed, guint added, gpointer m)
{
    ((FileModel *)m)->change(int(pos), int(removed), int(added));
}

/* As many as possible at a time, as others do much whenever something changes. */
void FileModel::drop(const QSet<TfFile *> &which)
{
    for (int last = int(files.size()) - 1; last >= 0; last--) {
        int first = last + 1;
        while (first > 0 && which.contains(files[first - 1]))
            first--;
        if (first > last)
            continue;
        beginRemoveRows({}, first, last);
        files.remove(first, last - first + 1);
        endRemoveRows();
        last = first;
    }
}

void FileModel::insert(QList<TfFile *> which)
{
    const auto place = [this](TfFile *f) {
        return int(std::lower_bound(files.begin(), files.end(), f, before) - files.begin());
    };
    std::sort(which.begin(), which.end(), before);
    for (qsizetype last = which.size(), first; last > 0; last = first) {
        const int row = place(which[last - 1]);
        for (first = last - 1; first > 0 && place(which[first - 1]) == row;)
            first--;
        beginInsertRows({}, row, row + int(last - first) - 1);
        files = files.mid(0, row) + which.mid(first, last - first) + files.mid(row);
        endInsertRows();
    }
}

/* Often most of them are the same as before. These stay as they are, along with whether they
 * are selected. */
void FileModel::change(int pos, int removed, int added)
{
    const QList<TfFile *> gone = same.mid(pos, removed);
    QList<TfFile *> come;
    for (int i = 0; i < added; i++)
        come << TF_FILE(g_list_model_get_item(source, guint(pos + i)));
    const QSet<TfFile *> old(gone.begin(), gone.end()), now(come.begin(), come.end());
    const QSet<TfFile *> leave = old - now, fresh = now - old;
    same = same.mid(0, pos) + come + same.mid(pos + removed);
    changing = true;
    if (files.size() == leave.size()) {
        beginResetModel();
        files = same;
        std::sort(files.begin(), files.end(), before);
        endResetModel();
    } else {
        drop(leave);
        insert(fresh.values());
    }
    changing = false;
    for (TfFile *f : gone)
        g_object_unref(f);
}

/* ======================================================================== */
/* Where everything is                                                       */
/* ======================================================================== */

#define PAD         5
#define EDGE        10              /* beside the rows */
#define SIDE        (EDGE + 10)     /* space beside the list, to click on the folder itself */
#define THUMB_MAX   192

/* For settings.qt_zoom, as icons and in the list. */
static const int icon_sizes[] = {16, 22, 32, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192};
static const int list_sizes[] = {16, 20, 22, 24, 32, 36, 40, 48, 56, 64, 80, 96, 128};

enum { BEFORE, NAME, SIZE, TIME, AFTER, N_SECTIONS };       /* of the header */

/* What is in a column begins, or ends, this far from its edge. So do the titles above. */
static int inset(int section)
{
    return section == NAME ? PAD : section == SIZE ? 16 : 10;
}

/* Flat in any style, each title right above what belongs to it. */
class Titles : public QHeaderView {
public:
    explicit Titles(QWidget *in) : QHeaderView(Qt::Horizontal, in) { setMouseTracking(true); }
    QSize sizeHint() const override { return QSize(100, fontMetrics().height() + 18); }
protected:
    void paintSection(QPainter *p, const QRect &r, int section) const override
    {
        const QColor base = palette().color(QPalette::Base);
        const QColor text = palette().color(QPalette::Active, QPalette::Text);
        const int over = logicalIndexAt(viewport()->mapFromGlobal(QCursor::pos()));
        const bool titled = section >= NAME && section <= TIME, up = sortIndicatorOrder() ==
                                                                     Qt::AscendingOrder;
        const QString title = model()->headerData(section, Qt::Horizontal).toString();
        const int w = fontMetrics().horizontalAdvance(title), in = inset(section);
        p->fillRect(r, base);
        p->fillRect(QRect(r.x(), r.bottom(), r.width(), 1), line_colour(palette()));
        if (!titled)
            return;
        if (underMouse() && over == section)
            draw_row(p, r.adjusted(1, 5, -1, -5), palette(), false, true, true);
        QRect place(r.x() + in, r.y(), qMin(w + 2, r.width() - 2 * in), r.height());
        QRect sign(place.right() + 6, r.y(), 10, r.height());
        if (section == SIZE) {
            place.moveRight(r.right() - in);
            sign.moveRight(place.left() - 6);
        }
        place = QStyle::visualRect(layoutDirection(), r, place);
        sign = QStyle::visualRect(layoutDirection(), r, sign);
        p->setFont(font());
        p->setPen(mix(text, base, sortIndicatorSection() == section ? 0.95 : 0.65));
        p->drawText(place, Qt::AlignCenter | Qt::TextSingleLine, title);
        if (sortIndicatorSection() == section)
            draw_chevron(p, sign, up ? 0 : 2, mix(text, base, 0.75), 3.5);
    }
    void leaveEvent(QEvent *e) override
    {
        QHeaderView::leaveEvent(e);
        viewport()->update();
    }
    void mouseMoveEvent(QMouseEvent *e) override
    {
        QHeaderView::mouseMoveEvent(e);
        viewport()->update();
    }
};

FileView::FileView(FolderPage *of, FileModel *m)
    : page(of), model(m), header(new Titles(this))
{
    auto *titles = new QStandardItemModel(0, N_SECTIONS, header);
    titles->setHorizontalHeaderLabels({"", "Name", "Size", "Changed", ""});
    header->setModel(titles);
    header->setSectionsClickable(true);
    header->setSortIndicatorShown(true);
    header->setHighlightSections(false);
    header->setMinimumSectionSize(SIDE);
    header->setSectionResizeMode(NAME, QHeaderView::Stretch);
    header->setSectionResizeMode(BEFORE, QHeaderView::Fixed);
    header->setSectionResizeMode(AFTER, QHeaderView::Fixed);
    const QFontMetrics fm(font());
    header->resizeSection(BEFORE, SIDE);
    header->resizeSection(AFTER, SIDE);
    header->resizeSection(SIZE, fm.horizontalAdvance("8888.8 MB") + 36);
    header->resizeSection(TIME, fm.horizontalAdvance("Yesterday, 88:88 MMM") + 24);
    QFont less = small_font(this);
    less.setWeight(QFont::DemiBold);
    header->setFont(less);
    connect(header, &QHeaderView::sectionResized, this, [this] { viewport()->update(); });
    connect(header, &QHeaderView::sortIndicatorChanged, this,
            [this](int section, Qt::SortOrder order) { headerClicked(section, order); });

    setModel(m);
    setAccessibleName("Files");
    setFrameShape(NoFrame);
    setSelectionMode(ExtendedSelection);
    setSelectionRectVisible(true);              /* or clicks beside the files do nothing */
    setEditTriggers(NoEditTriggers);
    setVerticalScrollMode(ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setAcceptDrops(true);
    setMouseTracking(true);
    tidy_timer.setSingleShot(true);
    tidy_timer.setInterval(80);
    connect(&tidy_timer, &QTimer::timeout, this, [this] { tidy(); });
    connect(this, &QListView::activated, this, [this](const QModelIndex &i) {
        const auto mods = QGuiApplication::keyboardModifiers();
        if (modified_click)
            return;
        if (QGuiApplication::mouseButtons() || clicking)
            win->openedByMouse();
        page->activated(i.row(), mods & Qt::ControlModifier);
    });
    measure();
}

FileView::~FileView()
{
    for (TfFile *f : shown.keys())
        forget(f);
}

void FileView::headerClicked(int section, Qt::SortOrder order)
{
    if (section < NAME || section > TIME) {     /* back to what it was */
        QSignalBlocker quiet(header);
        header->setSortIndicator(NAME + settings.sort_key,
                                 settings.sort_descending ? Qt::DescendingOrder
                                                          : Qt::AscendingOrder);
        return;
    }
    settings.sort_key = section - NAME;
    settings.sort_descending = order == Qt::DescendingOrder;
    settings_save();
    page->sort();
}

void FileView::measure()
{
    const QFontMetrics fm(font()), small(small_font(this));
    const int width = viewport()->width();
    grid = settings.grid;
    icon = (grid ? icon_sizes : list_sizes)[settings.qt_zoom];
    if (grid) {
        const int wanted = qMax(icon + 8 * PAD, 17 * fm.averageCharWidth());
        columns = qMax(1, width / wanted);
        size = QSize(width / columns, icon + 2 * fm.height() + 6 * PAD +
                                          (settings.details ? small.height() : 0));
    } else {
        const int second = settings.details || two_lines ? small.height() : 0;
        columns = 1;
        size = QSize(width, qMax(icon + 10, fm.height() + second + 14));
    }
}

/* What is at the top stays there, whatever becomes of its size. */
void FileView::updateGeometries()
{
    QScrollBar *bar = verticalScrollBar();
    const int high = settings.grid ? 0 : header->sizeHint().height();
    if (measuring)
        return;
    measuring = true;
    const QSize old = size;
    const int top = size.height() ? bar->value() / size.height() * columns : 0;
    const int part = size.height() ? bar->value() % size.height() : 0;
    setViewportMargins(0, high, 0, 0);
    header->setVisible(!settings.grid);
    header->setGeometry(viewport()->x(), viewport()->y() - high, viewport()->width(), high);
    measure();
    const int rows = (count() + columns - 1) / columns;
    bar->setSingleStep(qMax(20, fontMetrics().height() * 2));
    bar->setPageStep(viewport()->height());
    bar->setRange(0, qMax(0, rows * size.height() + 2 * PAD - viewport()->height()));
    if (size != old)
        bar->setValue(top / columns * size.height() + qMin(part, size.height() - 1));
    measuring = false;
    tidy_timer.start();
}

/* Nothing of what a list does for this is needed. */
void FileView::doItemsLayout()
{
    QAbstractItemView::doItemsLayout();
}

void FileView::reset()
{
    for (TfFile *f : shown.keys())
        forget(f);
    QListView::reset();
    verticalScrollBar()->setValue(0);
}

void FileView::relayout()
{
    QSignalBlocker quiet(header);
    header->setSortIndicator(NAME + settings.sort_key, settings.sort_descending
                                                           ? Qt::DescendingOrder
                                                           : Qt::AscendingOrder);
    for (Shown &s : shown)
        s.picture = QPixmap();
    updateGeometries();
    viewport()->update();
}

QRect FileView::cell(int row) const
{
    const QRect r(row % columns * size.width(),
                  row / columns * size.height() + PAD - verticalOffset(), size.width(),
                  size.height());
    return QStyle::visualRect(layoutDirection(), viewport()->rect(), r);
}

QRect FileView::visualRect(const QModelIndex &i) const
{
    return i.isValid() ? cell(i.row()) : QRect();
}

int FileView::rowAt(const QPoint &at) const
{
    const QPoint p = QStyle::visualPos(layoutDirection(), viewport()->rect(), at);
    const int y = p.y() + verticalOffset() - PAD, column = p.x() / qMax(1, size.width());
    const int row = y < 0 || p.x() < 0 || column >= columns
                        ? -1 : y / size.height() * columns + column;
    return row < count() ? row : -1;
}

FileView::Name FileView::layOut(const TfFile *f) const
{
    const QFontMetrics fm(font());
    const int most = size.width() - 4 * PAD;
    QString left = QString::fromUtf8(f->shown);
    Name n = {{}, 0};
    if (fm.horizontalAdvance(left) > most) {
        QTextOption how;
        how.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        QTextLayout text(left, font());
        text.setTextOption(how);
        text.beginLayout();
        QTextLine line = text.createLine();
        line.setLineWidth(most);
        n.lines << left.left(line.textLength()).trimmed();
        left = left.mid(line.textLength());
        text.endLayout();
    }
    n.lines << fm.elidedText(left, Qt::ElideMiddle, most);
    for (const QString &l : std::as_const(n.lines))
        n.width = qMax(n.width, fm.horizontalAdvance(l));
    return n;
}

/* The second line: size or number of items, and in the list where something was found. */
QString FileView::below(const TfFile *f) const
{
    return take(tf_file_details(f, !grid));
}

QRect FileView::inside(int row) const
{
    const TfFile *f = model->at(row);
    const QFontMetrics fm(font()), small(small_font(this));
    const QRect r = cell(row);
    if (grid) {
        const Name n = layOut(f);
        const QString more = below(f);
        const int w = qMax(qMax(icon, n.width), small.horizontalAdvance(more)) + 4 * PAD;
        const int h = icon + 4 * PAD + int(n.lines.size()) * fm.height() +
                      (more.isEmpty() ? 0 : small.height());
        const int wide = qMin(w, r.width() - PAD);
        return QRect(r.x() + (r.width() - wide) / 2, r.y() + 1, wide, h);
    }
    const int text = qMax(fm.horizontalAdvance(QString::fromUtf8(f->shown)),
                          small.horizontalAdvance(below(f)));
    const int w = qMin(icon + 3 * PAD + text, header->sectionSize(NAME));
    return QStyle::visualRect(layoutDirection(), r, QRect(r.x() + SIDE, r.y(), w, r.height()));
}

/* Beside a picture and its name there is only the folder. In the list, the whole row belongs
 * to a file. */
QModelIndex FileView::indexAt(const QPoint &at) const
{
    const int row = rowAt(at);
    const bool on = row >= 0 && (grid ? inside(row).contains(at)
                                      : at.x() >= SIDE && at.x() < viewport()->width() - SIDE);
    return on ? model->index(row) : QModelIndex();
}

void FileView::scrollTo(const QModelIndex &i, ScrollHint)
{
    if (!i.isValid())
        return;
    executeDelayedItemsLayout();
    const QRect r = cell(i.row()).adjusted(0, -PAD, 0, PAD), v = viewport()->rect();
    QScrollBar *bar = verticalScrollBar();
    if (r.top() < v.top() || r.height() > v.height())
        bar->setValue(bar->value() + r.top());
    else if (r.bottom() > v.bottom())
        bar->setValue(bar->value() + r.bottom() - v.bottom());
}

void FileView::scrollContentsBy(int dx, int dy)
{
    viewport()->scroll(0, dy);
    if (band.isValid())
        viewport()->update();
    tidy_timer.start();
}

void FileView::resizeEvent(QResizeEvent *)
{
    updateGeometries();
}

/* ======================================================================== */
/* What is selected                                                          */
/* ======================================================================== */

int FileView::selectedCount() const
{
    int n = 0;
    for (const QItemSelectionRange &r : selectionModel()->selection())
        n += r.height();
    return n;
}

QList<int> FileView::selectedRows() const
{
    QList<int> rows;
    for (const QItemSelectionRange &r : selectionModel()->selection())
        for (int i = r.top(); i <= r.bottom(); i++)
            rows << i;
    std::sort(rows.begin(), rows.end());
    return rows;
}

void FileView::toStart()
{
    if (count())
        selectionModel()->setCurrentIndex(model->index(0), QItemSelectionModel::NoUpdate);
}

QModelIndex FileView::moveCursor(CursorAction action, Qt::KeyboardModifiers)
{
    const int n = count(), at = currentIndex().row();
    const int forward = isRightToLeft() ? -1 : 1;
    const int screen = qMax(1, viewport()->height() / size.height()) * columns;
    int to = at;
    if (!n || at < 0)
        return model->index(0);
    switch (action) {
    case MoveUp:
        to = at - columns;
        break;
    case MoveDown:                  /* the last row can be shorter than this one */
        to = at / columns < (n - 1) / columns ? qMin(at + columns, n - 1) : at;
        break;
    case MoveLeft:
        to = grid ? at - forward : at;
        break;
    case MoveRight:
        to = grid ? at + forward : at;
        break;
    case MoveHome:
        to = 0;
        break;
    case MoveEnd:
        to = n - 1;
        break;
    case MovePageUp:
        to = qMax(at - screen, at % columns);
        break;
    case MovePageDown:
        to = qMin(at + screen, n - 1);
        break;
    case MoveNext:
        to = at + 1;
        break;
    case MovePrevious:
        to = at - 1;
        break;
    }
    return model->index(to < 0 || to >= n ? at : to);
}

/* r goes from where it began to where it is now, in whatever direction. */
void FileView::setSelection(const QRect &r, QItemSelectionModel::SelectionFlags how)
{
    QItemSelection chosen;
    if (state() != DragSelectingState) {
        const int a = rowAt(r.topLeft()), b = rowAt(r.bottomRight());
        if (a >= 0 && b >= 0)
            chosen.select(model->index(qMin(a, b)), model->index(qMax(a, b)));
        selectionModel()->select(chosen, how);
        return;
    }
    const QRect area = QRect(r.topLeft(), r.bottomRight()).normalized();
    const int first = qMax(0, (area.top() + verticalOffset() - PAD) / size.height()) * columns;
    const int last = qMin(count(), ((area.bottom() + verticalOffset()) / size.height() + 1) *
                                       columns);
    for (int row = first, from = -1; row <= last; row++) {
        const bool in = row < last && area.intersects(cell(row)) &&
                        area.intersects(inside(row));
        if (in && from < 0)
            from = row;
        if (!in && from >= 0) {
            chosen.append(QItemSelectionRange(model->index(from), model->index(row - 1)));
            from = -1;
        }
    }
    selectionModel()->select(chosen, how);
}

QRegion FileView::visualRegionForSelection(const QItemSelection &selection) const
{
    const int first = qMax(0, verticalOffset() / size.height()) * columns;
    const int last = first + (viewport()->height() / size.height() + 2) * columns;
    QRegion region;
    for (const QItemSelectionRange &r : selection)
        for (int i = qMax(first, r.top()); i <= qMin(last, r.bottom()); i++)
            region += cell(i);
    return region;
}

/* For screen readers. QListView would do it, but with numbers from its own layout. */
static void tell(QWidget *w, QAccessible::Event what, int row)
{
    if (!QAccessible::isActive() || row < 0)
        return;
    QAccessibleEvent e(w, what);
    e.setChild(row);
    QAccessible::updateAccessibility(&e);
}

void FileView::selectionChanged(const QItemSelection &on, const QItemSelection &off)
{
    QAbstractItemView::selectionChanged(on, off);
    if (model->isChanging())
        return;
    if (!on.isEmpty())
        tell(this, QAccessible::SelectionAdd, on[0].top());
    if (!off.isEmpty())
        tell(this, QAccessible::SelectionRemove, off[0].top());
    page->selectionChanged();
}

void FileView::currentChanged(const QModelIndex &now, const QModelIndex &before)
{
    QAbstractItemView::currentChanged(now, before);
    tell(this, QAccessible::Focus, now.row());
}

/* ======================================================================== */
/* Files that can be seen                                                    */
/* ======================================================================== */

static void file_changed(TfFile *f, gpointer view)
{
    ((FileView *)view)->fileChanged(f);
}

void FileView::fileChanged(TfFile *f)
{
    shown[f].picture = QPixmap();
    viewport()->update(cell(model->rowOf(f)));
}

/* Whatever is drawn can be seen. Pictures of it are loaded from then on. */
void FileView::seen(TfFile *f)
{
    if (shown.contains(f))
        return;
    g_object_ref(f);
    shown.insert(f, {g_signal_connect(f, "changed", G_CALLBACK(file_changed), this), {}});
    tf_file_show(f, page->vault);
}

void FileView::forget(TfFile *f)
{
    g_signal_handler_disconnect(f, shown.take(f).handler);
    tf_file_hide(f);
    g_object_unref(f);
}

void FileView::tidy()
{
    for (TfFile *f : shown.keys()) {
        const int row = model->rowOf(f);
        if (row < 0 || !cell(row).intersects(viewport()->rect()) || !isVisible())
            forget(f);
    }
}

void FileView::hideEvent(QHideEvent *e)
{
    QListView::hideEvent(e);
    tidy_timer.start();
}

/* ======================================================================== */
/* Drawing                                                                   */
/* ======================================================================== */

void FileView::drawIcon(QPainter *p, TfFile *f, const QRect &r)
{
    const auto *thumb = settings.thumbnails ? (const QImage *)f->thumb : nullptr;
    QPixmap &picture = shown[f].picture;
    if (!thumb) {
        const QIcon sign = file_icon(f->kind, QString::fromUtf8(f->shown));
        if (icon <= 24)
            sign.paint(p, r, Qt::AlignCenter);
        else
            p->drawPixmap(r.topLeft(), large_icon(sign, icon, devicePixelRatioF()));
        return;
    }
    if (picture.isNull()) {         /* of the size that is needed, or it would look rough */
        const qreal k = devicePixelRatioF();
        const QSize room = r.size() * k;
        const bool fits = thumb->width() <= room.width() && thumb->height() <= room.height();
        picture = QPixmap::fromImage(
            fits && icon < THUMB_MAX ? *thumb : thumb->scaled(room, Qt::KeepAspectRatio,
                                                              Qt::SmoothTransformation));
        picture.setDevicePixelRatio(k);
    }
    const QSize s = picture.deviceIndependentSize().toSize();
    const QRect at(r.x() + (r.width() - s.width()) / 2, r.y() + (r.height() - s.height()) / 2,
                   s.width(), s.height());
    QColor edge = palette().color(QPalette::Text);
    edge.setAlphaF(0.18f);
    p->drawPixmap(at, picture);
    p->setPen(edge);                /* or white paper would have none on white */
    p->drawRect(at.adjusted(0, 0, -1, -1));
}

void FileView::drawInGrid(QPainter *p, TfFile *f, const QRect &r, const Look &look)
{
    const Name n = layOut(f);
    const int high = fontMetrics().height();
    QRect line(r.x(), r.y() + icon + 3 * PAD, r.width(), high);
    drawIcon(p, f, QRect(r.x() + (r.width() - icon) / 2, r.y() + 2 * PAD, icon, icon));
    p->setPen(look.text);
    p->setFont(font());
    for (const QString &text : n.lines) {
        p->drawText(line, Qt::AlignCenter | Qt::TextSingleLine, text);
        line.translate(0, high);
    }
    p->setPen(look.dim);
    p->setFont(small_font(this));
    line.setHeight(QFontMetrics(small_font(this)).height());
    p->drawText(line, Qt::AlignCenter | Qt::TextSingleLine, below(f));
}

void FileView::drawInRow(QPainter *p, TfFile *f, const QRect &r, const Look &look)
{
    const QFontMetrics fm(font()), sfm(small_font(this));
    const QString more = below(f);
    const int x = SIDE + icon + 3 * PAD, w = SIDE + header->sectionSize(NAME) - x - PAD;
    const int top = (r.height() - fm.height() - (more.isEmpty() ? 0 : sfm.height())) / 2;
    const int lead = int(Qt::AlignLeading | Qt::AlignVCenter) | Qt::TextSingleLine;
    const auto side = [this, &r](int left, int down, int width, int height) {
        return QStyle::visualRect(layoutDirection(), r,
                                  QRect(r.x() + left, r.y() + down, width, height));
    };
    const auto column = [this, &r, &fm](int section) {
        return QRect(header->sectionViewportPosition(section) + inset(section),
                     r.y() + (r.height() - fm.height()) / 2,
                     header->sectionSize(section) - 2 * inset(section), fm.height());
    };
    const QString line = fm.elidedText(QString::fromUtf8(f->shown), Qt::ElideMiddle, w);
    drawIcon(p, f, side(SIDE + PAD, (r.height() - icon) / 2, icon, icon));
    p->setFont(font());
    p->setPen(look.text);
    p->drawText(side(x, top, w, fm.height()), lead, line);
    p->setPen(look.dim);
    p->drawText(column(SIZE), Qt::AlignTrailing | Qt::AlignVCenter,
                f->size_known ? take(format_size(f->size)) : QString());
    p->drawText(column(TIME), lead,
                fm.elidedText(take(format_time(f->mtime / 1000000000)), Qt::ElideRight,
                              column(TIME).width()));
    p->setFont(small_font(this));
    p->drawText(side(x, top + fm.height(), w, sfm.height()), lead,
                sfm.elidedText(more, Qt::ElideMiddle, w));
}

void FileView::drawFile(QPainter *p, int row)
{
    TfFile *f = model->at(row);
    const QModelIndex index = model->index(row);
    const QRect r = cell(row);
    const QRect around = grid ? inside(row) : r.adjusted(EDGE, 1, -EDGE, -1);
    const bool chosen = selectionModel()->isSelected(index) || row == drop_row;
    const Look look = {palette().color(QPalette::Active, QPalette::Text),
                       dimmed(palette().color(QPalette::Active, QPalette::Text),
                              palette().color(QPalette::Base))};
    seen(f);
    draw_row(p, around, palette(), chosen, indexAt(pointer) == index, isActiveWindow());
    p->save();
    if (f->cut)
        p->setOpacity(0.5);
    if (grid)
        drawInGrid(p, f, r, look);
    else
        drawInRow(p, f, r, look);
    p->restore();
    const bool ring = index == currentIndex() && hasFocus() && by_keyboard();
    if (index == currentIndex())
        marked = chosen || ring;
    if (ring) {
        QStyleOptionFocusRect focus;
        focus.initFrom(this);
        focus.rect = around;
        focus.state |= QStyle::State_KeyboardFocusChange | QStyle::State_Item |
                       QStyle::State_HasFocus;
        focus.backgroundColor = palette().color(chosen ? QPalette::Highlight : QPalette::Base);
        style()->drawPrimitive(QStyle::PE_FrameFocusRect, &focus, p, this);
    }
}

void FileView::paintEvent(QPaintEvent *e)
{
    QPainter p(viewport());
    const int from = e->rect().top() + verticalOffset() - PAD;
    const int first = qMax(0, from / size.height()) * columns;
    const int last = qMin(count(), ((from + e->rect().height()) / size.height() + 1) * columns);
    for (int row = first; row < last; row++)
        if (e->region().intersects(cell(row)))
            drawFile(&p, row);
    if (band.isValid()) {
        QStyleOptionRubberBand o;
        o.initFrom(this);
        o.shape = QRubberBand::Rectangle;
        o.opaque = false;
        o.rect = band.translated(0, -verticalOffset());
        style()->drawControl(QStyle::CE_RubberBand, &o, &p, this);
    }
    if (drop_all) {
        p.setPen(QPen(palette().color(QPalette::Highlight), 2));
        p.drawRect(viewport()->rect().adjusted(1, 1, -1, -1));
    }
}

/* ======================================================================== */
/* The mouse                                                                 */
/* ======================================================================== */

static bool is_side(const QMouseEvent *e)
{
    return e->button() == Qt::BackButton || e->button() == Qt::ForwardButton;
}

/* Dragging moves files or selects with a rectangle, depending on where it begins. */
void FileView::mousePressEvent(QMouseEvent *e)
{
    const QPoint pos = e->position().toPoint();
    const QModelIndex i = indexAt(pos);
    if (is_side(e)) {
        e->ignore();                /* the page goes back or forward */
        return;
    }
    if (e->button() == Qt::MiddleButton) {
        middle = i;
        return;
    }
    press = pos + QPoint(0, verticalOffset());
    setDragEnabled(i.isValid() && inside(i.row()).contains(pos));
    QAbstractItemView::mousePressEvent(e);
}

void FileView::mouseMoveEvent(QMouseEvent *e)
{
    QAbstractItemView::mouseMoveEvent(e);
    if (state() != DragSelectingState)
        return;
    band = QRect(press, e->position().toPoint() + QPoint(0, verticalOffset())).normalized();
    viewport()->update();
}

void FileView::mouseReleaseEvent(QMouseEvent *e)
{
    const QModelIndex i = indexAt(e->position().toPoint());
    band = QRect();
    viewport()->update();
    if (e->button() == Qt::MiddleButton) {
        if (i.isValid() && middle == i)
            page->activated(i.row(), true);
        return;
    }
    /* Where one click opens files, some more keys mean that they are to be selected. */
    modified_click = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    clicking = true;
    QAbstractItemView::mouseReleaseEvent(e);
    clicking = modified_click = false;
}

void FileView::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (is_side(e) || e->button() == Qt::MiddleButton)
        mousePressEvent(e);
    else
        QAbstractItemView::mouseDoubleClickEvent(e);
}

void FileView::wheelEvent(QWheelEvent *e)
{
    if (!(e->modifiers() & Qt::ControlModifier)) {
        QAbstractItemView::wheelEvent(e);
        return;
    }
    wheel += e->angleDelta().y();   /* some send many small steps */
    if (qAbs(wheel) >= 120) {
        page->zoom(settings.qt_zoom + wheel / 120);
        wheel %= 120;
    }
    e->accept();
}

/* Qt would copy the name to the clipboard, and would not take it back. */
void FileView::keyPressEvent(QKeyEvent *e)
{
    const int key = e->key(), last = model->rowCount() - 1;
    const bool from_there = key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_Left ||
                            key == Qt::Key_Right || key == Qt::Key_Return ||
                            key == Qt::Key_Enter || key == Qt::Key_Space ||
                            key == Qt::Key_Home || key == Qt::Key_End;
    if (e == QKeySequence::Copy) {
        e->ignore();
    } else if (from_there && !marked && !selectedCount() && last >= 0 &&
               !(e->modifiers() & ~Qt::KeypadModifier)) {
        /* Nobody can see yet where it would start from, so that is shown first. */
        setCurrentIndex(model->index(key == Qt::Key_Home  ? 0
                                     : key == Qt::Key_End ? last
                                                          : qMax(0, currentIndex().row())));
    } else {
        QAbstractItemView::keyPressEvent(e);
    }
}

void FileView::contextMenuEvent(QContextMenuEvent *e)
{
    QPoint at = e->pos();
    if (e->reason() == QContextMenuEvent::Keyboard)
        at = selectedCount() && currentIndex().isValid() ? inside(currentIndex().row()).center()
                                                         : QPoint(60, 60);
    else if (!indexAt(at).isValid())
        clearRows();
    page->showMenu(viewport()->mapToGlobal(at));
}

bool FileView::viewportEvent(QEvent *e)
{
    if (e->type() == QEvent::HoverMove || e->type() == QEvent::HoverEnter)
        pointer = static_cast<QHoverEvent *>(e)->position().toPoint();
    else if (e->type() == QEvent::HoverLeave || e->type() == QEvent::Leave)
        pointer = {-1, -1};
    if (e->type() != QEvent::ToolTip)
        return QListView::viewportEvent(e);
    /* The whole name if it had to be shortened, and where something was found. */
    const auto *help = static_cast<QHelpEvent *>(e);
    const QModelIndex i = indexAt(help->pos());
    const TfFile *f = i.isValid() && inside(i.row()).contains(help->pos()) ? model->at(i.row())
                                                                           : nullptr;
    const QString name = f ? QString::fromUtf8(f->shown) : QString();
    const auto letters = [](QString s) { return s.remove(' '); };
    const bool cut = f && (grid ? letters(layOut(f).lines.join("")) != letters(name)
                                : fontMetrics().horizontalAdvance(name) + icon + 5 * PAD >
                                      header->sectionSize(NAME));
    const QString place = f && f->place ? QString::fromUtf8(f->place) : QString();
    QStringList tip;
    if (cut)
        tip << name;
    if (grid && !place.isEmpty())
        tip << place;
    QToolTip::showText(help->globalPos(), tip.join('\n').toHtmlEscaped(), viewport());
    return true;
}

/* ---- dropping -------------------------------------------------------------------------- */

void FileView::startDrag(Qt::DropActions)
{
    band = QRect();
    page->drag();
}

void FileView::dropMark(int row, bool all)
{
    if (row == drop_row && all == drop_all)
        return;
    drop_row = row;
    drop_all = all;
    viewport()->update();
}

/* Where something dropped here would go. */
const char *FileView::dropPlace(const QPoint &at, int *row) const
{
    const QModelIndex i = indexAt(at);
    *row = -1;
    if (i.isValid() && model->at(i.row())->kind == FILE_FOLDER) {
        *row = i.row();
        return model->at(*row)->path;
    }
    return folder_query(page->folder) ? nullptr : folder_dir(page->folder);
}

void FileView::dragEnterEvent(QDragEnterEvent *e)
{
    e->setAccepted(e->mimeData()->hasUrls() || parcel_in(e->mimeData()));
}

void FileView::dragMoveEvent(QDragMoveEvent *e)
{
    const QPoint at = e->position().toPoint();
    const int margin = 2 * fontMetrics().height();
    int row;
    const Qt::DropAction a = drop_action(e, page->tv, dropPlace(at, &row));
    dropMark(a != Qt::IgnoreAction ? row : -1, a != Qt::IgnoreAction && row < 0);
    e->setDropAction(a);
    e->setAccepted(a != Qt::IgnoreAction);
    if (at.y() < margin || at.y() > viewport()->height() - margin)
        startAutoScroll();
    else
        stopAutoScroll();
}

void FileView::dragLeaveEvent(QDragLeaveEvent *)
{
    stopAutoScroll();
    dropMark(-1, false);
}

void FileView::dropEvent(QDropEvent *e)
{
    int row;
    const QByteArray dest = dropPlace(e->position().toPoint(), &row);
    stopAutoScroll();
    dropMark(-1, false);
    take_drop(e, page->tv, dest.isEmpty() ? nullptr : dest.constData());
}
