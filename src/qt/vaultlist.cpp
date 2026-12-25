/* TuxFS - the panel at the side: the vaults, and what is being done with files.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

#define ROW_TYPE "application/x-tuxfs-vault"

QIcon vault_icon(TfVault *tv)
{
    return icon(tv->mount ? "mount" : tv->vault ? "unlock" : "lock");
}

/* ======================================================================== */
/* The list                                                                  */
/* ======================================================================== */

class VaultModel : public QAbstractListModel {
public:
    int rowCount(const QModelIndex &parent = {}) const override { return int(all.size()); }
    QVariant data(const QModelIndex &i, int role) const override;
    Qt::ItemFlags flags(const QModelIndex &i) const override
    {
        return QAbstractListModel::flags(i) | Qt::ItemIsDragEnabled;
    }
    TfVault *at(int row) const { return all.value(row); }
    void reload(Func changed);
private:
    static QString about(TfVault *tv);
    QList<Ref<TfVault>> all;
    std::unique_ptr<QObject> listens;           /* to these, for as long as it exists */
};

QString VaultModel::about(TfVault *tv)
{
    return QStringLiteral("%1 · %2").arg(vault_type_name(tv->type),
                                         tv->mount            ? "mounted"
                                         : tv->vault          ? "unlocked"
                                         : tv->busy && tv->step ? "one moment…" : "locked");
}

QVariant VaultModel::data(const QModelIndex &i, int role) const
{
    TfVault *tv = at(i.row());
    if (!tv)
        return {};
    switch (role) {
    case Qt::DisplayRole:
        return QString::fromUtf8(tv->name);
    case Qt::UserRole:
        return about(tv);
    case Qt::AccessibleTextRole:
        return QStringLiteral("%1, %2").arg(tv->name, about(tv));
    case Qt::ToolTipRole:
        return take(home_relative(tv->path));
    case Qt::DecorationRole:
        return vault_icon(tv);
    }
    return {};
}

void VaultModel::reload(Func changed)
{
    beginResetModel();
    all.clear();
    listens = std::make_unique<QObject>();
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = TF_VAULT(g_list_model_get_item(vaults(), i));
        all << Ref<TfVault>(tv);
        on_signal(tv, "changed", listens.get(), [this, i, changed] {
            Q_EMIT dataChanged(index(int(i)), index(int(i)));
            changed();
        });
    }
    endResetModel();
    changed();
}

/* An icon, the name and what state the vault is in. At the end there is space for a button. */
class VaultDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    enum { GAP = 8, ICON = 22, BEFORE = GAP + ICON + GAP, AFTER = 6 };     /* the text */
    QSize sizeHint(const QStyleOptionViewItem &o, const QModelIndex &) const override
    {
        const QFontMetrics small(small_font(static_cast<const QWidget *>(parent())));
        return QSize(100, o.fontMetrics.height() + small.height() + 10);
    }
    void updateEditorGeometry(QWidget *w, const QStyleOptionViewItem &o,
                              const QModelIndex &) const override
    {
        w->setGeometry(QStyle::alignedRect(o.direction, Qt::AlignRight | Qt::AlignVCenter,
                                           w->sizeHint(), o.rect.adjusted(4, 0, -4, 0)));
    }
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override;
};

void VaultDelegate::paint(QPainter *p, const QStyleOptionViewItem &given,
                          const QModelIndex &i) const
{
    const auto *view = static_cast<const QAbstractItemView *>(parent());
    QStyleOptionViewItem o = given;
    use_colours(&o);
    const QStyle *style = view->style();
    const bool chosen = o.state & QStyle::State_Selected;
    const QWidget *button = view->indexWidget(i);
    const QColor text = o.palette.color(chosen ? QPalette::HighlightedText
                                               : QPalette::WindowText);
    const auto place = [&o](int left, int top, int w, int h) {
        return QStyle::visualRect(o.direction, o.rect,
                                  QRect(o.rect.x() + left, o.rect.y() + top, w, h));
    };
    o.viewItemPosition = QStyleOptionViewItem::OnlyOne;
    o.showDecorationSelected = true;
    style->drawPrimitive(QStyle::PE_PanelItemViewItem, &o, p, view);
    qvariant_cast<QIcon>(i.data(Qt::DecorationRole))
        .paint(p, place(GAP, (o.rect.height() - ICON) / 2, ICON, ICON), Qt::AlignCenter,
               icon_mode(o.palette, chosen));
    const int w = o.rect.width() - BEFORE - AFTER - (button ? button->sizeHint().width() : 0);
    const int high = o.fontMetrics.height();
    const QFont small = small_font(view);
    const QFontMetrics fm(small);
    p->save();
    p->setPen(text);
    p->setFont(o.font);
    p->drawText(place(BEFORE, 5, w, high), Qt::AlignLeading | Qt::AlignVCenter,
                o.fontMetrics.elidedText(i.data().toString(), Qt::ElideMiddle, w));
    if (!chosen)                    /* selected, it is hard enough to read in some themes */
        p->setPen(dimmed(text, o.palette.color(QPalette::Window)));
    p->setFont(small);
    p->drawText(place(BEFORE, 5 + high, w, fm.height()), Qt::AlignLeading | Qt::AlignVCenter,
                fm.elidedText(i.data(Qt::UserRole).toString(), Qt::ElideRight, w));
    p->restore();
}

/* A button in a row, which looks like a part of it. */
class RowButton : public QToolButton {
public:
    RowButton(const QListView *of, const QIcon &sign) : list(of)
    {
        setIcon(sign);
        setAutoRaise(true);
        setFocusPolicy(Qt::NoFocus);
    }
protected:
    void paintEvent(QPaintEvent *) override
    {
        QStylePainter p(this);
        QStyleOptionToolButton o;
        const QModelIndex row = list->indexAt(geometry().center());
        initStyleOption(&o);
        if (!list->hasFocus())          /* this is how the row is drawn, too */
            o.palette.setCurrentColorGroup(QPalette::Inactive);
        const QIcon sign = std::exchange(o.icon, QIcon());
        QRect place(QPoint(), o.iconSize);
        place.moveCenter(rect().center());
        p.drawComplexControl(QStyle::CC_ToolButton, o);
        sign.paint(&p, place, Qt::AlignCenter,
                   icon_mode(o.palette, list->selectionModel()->isSelected(row)));
    }
private:
    const QListView *list;
};

class VaultList : public QListView {
public:
    VaultList();
    TfVault *at(const QModelIndex &i) const
    {
        return i.isValid() ? model.at(i.row()) : nullptr;
    }
    void show(TfVault *tv);
protected:
    void currentChanged(const QModelIndex &now, const QModelIndex &before) override;
    void keyPressEvent(QKeyEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void startDrag(Qt::DropActions) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dragMoveEvent(QDragMoveEvent *e) override;
    void dragLeaveEvent(QDragLeaveEvent *) override { mark(-1, -1); }
    void dropEvent(QDropEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
private:
    void showButtons();
    void mark(int on, int before);
    int  gapAt(const QPoint &at) const;
    bool move(int from, int gap);
    VaultModel model;
    TfVault   *shown = nullptr;                 /* only to compare */
    bool       by_hand = false;                 /* with the mouse, or by show() */
    int        drop_on = -1, drop_before = -1;  /* rows, see mark() */
};

VaultList::VaultList()
{
    setModel(&model);
    setItemDelegate(new VaultDelegate(this));
    setFrameShape(NoFrame);
    setAccessibleName("Vaults");
    setUniformItemSizes(true);
    setVerticalScrollMode(ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setDragEnabled(true);
    setAcceptDrops(true);
    viewport()->setBackgroundRole(QPalette::Window);
    connect(this, &QListView::clicked, this, [this](const QModelIndex &i) {
        TfVault *tv = at(i);
        const bool in_new_tab = QGuiApplication::keyboardModifiers() & Qt::ControlModifier;
        if (tv && in_new_tab)
            win->openTab(tv, "/", true);
        else if (tv)
            win->select(tv);
        if (tv && !(in_new_tab && tv->vault))
            win->current()->takeFocus();
    });
    const auto reload = [this] {
        model.reload([this] { showButtons(); });
        show(shown);
    };
    on_signal(vaults(), "items-changed", this, reload);
    reload();
}

/* Marks the one whose page is shown. */
void VaultList::show(TfVault *tv)
{
    shown = tv;
    int row = model.rowCount() - 1;
    while (row >= 0 && model.at(row) != tv)
        row--;
    by_hand = true;
    if (row >= 0)
        setCurrentIndex(model.index(row));
    else
        clearSelection();
    by_hand = false;
}

/* The arrow keys show one page after the other, and the keyboard stays here meanwhile. */
void VaultList::currentChanged(const QModelIndex &now, const QModelIndex &before)
{
    QListView::currentChanged(now, before);
    if (!by_hand && hasFocus() && at(now))
        win->select(at(now));
}

void VaultList::keyPressEvent(QKeyEvent *e)
{
    if (e->key() != Qt::Key_Return && e->key() != Qt::Key_Enter)
        QListView::keyPressEvent(e);
    else if (at(currentIndex()))
        win->current()->takeFocus();
}

void VaultList::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    by_hand = true;
    QListView::mousePressEvent(e);
    by_hand = false;
}

void VaultList::mouseReleaseEvent(QMouseEvent *e)
{
    TfVault *tv = at(indexAt(e->position().toPoint()));
    if (e->button() == Qt::MiddleButton && tv)
        win->openTab(tv, "/", true);
    else if (e->button() == Qt::LeftButton)
        QListView::mouseReleaseEvent(e);
    show(shown);                    /* if it was not this one after all */
}

void VaultList::contextMenuEvent(QContextMenuEvent *e)
{
    const bool keys = e->reason() == QContextMenuEvent::Keyboard;
    const QModelIndex i = keys ? currentIndex() : indexAt(e->pos());
    const Ref<TfVault> tv = at(i);
    if (!tv)
        return;
    auto *m = new QMenu(this);
    m->setAttribute(Qt::WA_DeleteOnClose);
    connect(m->addAction(icon("tab-new"), "Open in new tab"), &QAction::triggered, this,
            [tv] { win->openTab(tv, "/", false); });
    m->addSeparator();
    win->addVaultActions(m, tv);
    m->popup(keys ? viewport()->mapToGlobal(visualRect(i).center()) : e->globalPos());
}

/* For locking those that are open, or a sign of being busy. */
void VaultList::showButtons()
{
    for (int row = 0; row < model.rowCount(); row++) {
        const QModelIndex i = model.index(row);
        const Ref<TfVault> tv = model.at(row);
        const char *wanted = tv->busy ? "busy" : tv->vault ? "open" : "";
        QWidget *w = indexWidget(i);
        if (w ? w->objectName() == QLatin1String(wanted) : !*wanted)
            continue;
        if (tv->busy) {
            w = new Spinner(18);
        } else if (tv->vault) {
            auto *b = new RowButton(this, icon("lock"));
            b->setAccessibleName("Lock this vault");
            b->setToolTip("Lock this vault");
            connect(b, &QToolButton::clicked, this, [tv] { vault_act(tv, "lock"); });
            w = b;
        } else {
            w = nullptr;
        }
        if (w)
            w->setObjectName(wanted);
        setIndexWidget(i, w);
    }
    updateEditorGeometries();
}

/* ---- dragging a vault to another place in the list, and files into a vault ------------- */

void VaultList::startDrag(Qt::DropActions)
{
    TfVault *tv = at(currentIndex());
    if (!tv)
        return;
    auto *m = new QMimeData;
    m->setData(ROW_TYPE, QByteArray::number(currentIndex().row()));
    drag_out(this, m, vault_icon(tv), QString::fromUtf8(tv->name), Qt::MoveAction);
    show(shown);
}

void VaultList::mark(int on, int before)
{
    drop_on = on;
    drop_before = before;
    viewport()->update();
}

/* The gap between two rows that is nearest: the number of the one after it. */
int VaultList::gapAt(const QPoint &at) const
{
    const QModelIndex i = indexAt(at);
    return !i.isValid() ? model.rowCount()
                        : i.row() + (at.y() > visualRect(i).center().y() ? 1 : 0);
}

/* In one step, so that nobody sees the list without it. */
bool VaultList::move(int from, int gap)
{
    const int to = gap > from ? gap - 1 : gap, lo = qMin(from, to);
    const guint n = guint(qMax(from, to) - lo + 1);
    if (from < 0 || from >= model.rowCount() || to >= model.rowCount())
        return false;
    g_autoptr(GPtrArray) order = g_ptr_array_new_with_free_func(g_object_unref);
    for (int i = lo; i < lo + int(n); i++)
        if (i != from)
            g_ptr_array_add(order, g_object_ref(model.at(i)));
    g_ptr_array_insert(order, to - lo, g_object_ref(model.at(from)));
    g_list_store_splice(G_LIST_STORE(vaults()), guint(lo), n, order->pdata, n);
    vaults_save();
    return true;
}

/* The folder of an open vault that files go to when they are dropped on its name. */
static QByteArray folder_for(TfVault *tv)
{
    const FolderPage *last = nullptr;
    for (const Page *p : win->pages(tv))
        if (auto *f = dynamic_cast<const FolderPage *>(p); f && (!last || f->used > last->used))
            last = f;
    return last ? last->path : QByteArray("/");
}

void VaultList::dragEnterEvent(QDragEnterEvent *e)
{
    const QMimeData *m = e->mimeData();
    e->setAccepted(m->hasFormat(ROW_TYPE) || m->hasUrls() || parcel_in(m));
}

void VaultList::dragMoveEvent(QDragMoveEvent *e)
{
    const QPoint pos = e->position().toPoint();
    TfVault *tv = at(indexAt(pos));
    Qt::DropAction a = Qt::CopyAction;          /* a locked one can say so */
    if (e->mimeData()->hasFormat(ROW_TYPE)) {
        a = Qt::MoveAction;
        mark(-1, gapAt(pos));
    } else {
        if (tv && tv->vault)
            a = drop_action(e, tv, folder_for(tv));
        else if (!tv && parcel_in(e->mimeData()))
            a = Qt::IgnoreAction;
        mark(tv && a != Qt::IgnoreAction ? indexAt(pos).row() : -1, -1);
    }
    e->setDropAction(a);
    e->setAccepted(a != Qt::IgnoreAction);
}

static void add_dropped(QDropEvent *e)
{
    GSList *files = files_in(e->mimeData());
    if (!vaults_add_files(files))
        tell("There is no vault among these",
             "To put files into a vault, drop them on its name in this list, or into the "
             "folder where they belong.");
    g_slist_free_full(files, g_object_unref);
    e->setDropAction(Qt::CopyAction);
    e->accept();
}

static void drop_on_vault(QDropEvent *e, TfVault *tv)
{
    /* Somebody who takes a vault there wants it in the list, not in another vault. */
    if (!parcel_in(e->mimeData())) {
        GSList *files = files_in(e->mimeData());
        const bool added = vaults_add_files(files);
        g_slist_free_full(files, g_object_unref);
        if (added)
            return;
    }
    if (tv->vault)
        take_drop(e, tv, folder_for(tv));
    else
        toast("“%s” is locked. Unlock it, then drop the files again.", tv->name);
}

void VaultList::dropEvent(QDropEvent *e)
{
    const QPoint pos = e->position().toPoint();
    const Ref<TfVault> tv = at(indexAt(pos));
    const int gap = gapAt(pos);
    mark(-1, -1);
    if (e->mimeData()->hasFormat(ROW_TYPE)) {
        e->setDropAction(Qt::MoveAction);
        e->setAccepted(move(e->mimeData()->data(ROW_TYPE).toInt(), gap));
    } else if (tv) {
        drop_on_vault(e, tv);
    } else if (e->mimeData()->hasUrls() && !parcel_in(e->mimeData())) {
        add_dropped(e);
    }
}

void VaultList::paintEvent(QPaintEvent *e)
{
    QListView::paintEvent(e);
    if (drop_on < 0 && drop_before < 0)
        return;
    QPainter p(viewport());
    QStyleOption o;
    o.initFrom(this);
    if (drop_on >= 0) {
        o.rect = visualRect(model.index(drop_on));
    } else {
        const int last = model.rowCount() - 1;
        const QRect r = visualRect(model.index(qMin(drop_before, last)));
        o.rect = QRect(r.x(), drop_before > last ? r.bottom() : r.top(), r.width(), 0);
    }
    style()->drawPrimitive(QStyle::PE_IndicatorItemViewItemDrop, &o, &p, this);
}

/* ======================================================================== */
/* The panel                                                                 */
/* ======================================================================== */

VaultPanel::VaultPanel() : activities(new QWidget), list(new VaultList)
{
    auto *all = new QVBoxLayout(this);
    auto *top = new QHBoxLayout;
    auto *title = text_label("Vaults", true);
    auto *add = new QToolButton;
    add->setIcon(icon("add"));
    add->setAutoRaise(true);
    add->setAccessibleName("Add a vault");
    add->setToolTip("Add a vault");
    connect(add, &QToolButton::clicked, this, [add] { win->showAddMenu(add); });
    all->setContentsMargins(0, 0, 0, 0);
    all->setSpacing(0);
    top->setContentsMargins(8, 3, 4, 3);
    top->addWidget(title);
    top->addStretch();
    top->addWidget(add);
    all->addLayout(top);
    all->addWidget(list, 1);
    all->addWidget(activities);
    auto *rows = new QVBoxLayout(activities);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(0);
    activities->hide();
    setMinimumWidth(18 * fontMetrics().averageCharWidth());
    setAcceptDrops(true);
}

/* So that the longest text below a name fits, between the icon and the button. */
QSize VaultPanel::sizeHint() const
{
    const QFontMetrics fm(small_font(this));
    const int text = fm.horizontalAdvance("gocryptfs · one moment…");
    const int button = RowButton(list, icon("lock")).sizeHint().width();
    return QSize(VaultDelegate::BEFORE + text + VaultDelegate::AFTER + button, 400);
}

void VaultPanel::show(TfVault *tv)
{
    list->show(tv);
}

bool VaultPanel::hasKeyboard() const
{
    return list->hasFocus();
}

void VaultPanel::takeFocus()
{
    list->setFocus();
}

void VaultPanel::dragEnterEvent(QDragEnterEvent *e)
{
    if (e->mimeData()->hasUrls() && !parcel_in(e->mimeData())) {
        e->setDropAction(Qt::CopyAction);
        e->accept();
    }
}

void VaultPanel::dropEvent(QDropEvent *e)
{
    add_dropped(e);
}

/* ======================================================================== */
/* File operations that run                                                  */
/* ======================================================================== */

class Activity : public QWidget {
public:
    explicit Activity(ActivityView *a);
    void update(const ActivityView *a);
private:
    QProgressBar *bar;
    QLabel       *detail;
};

Activity::Activity(ActivityView *a) : bar(new QProgressBar), detail(small_label())
{
    auto *grid = new QGridLayout(this);
    auto *what = text_label(a->what);
    auto *cancel = new QToolButton;
    cancel->setIcon(icon("dialog-cancel"));
    if (cancel->icon().isNull())
        cancel->setIcon(icon("close"));
    cancel->setAutoRaise(true);
    cancel->setAccessibleName("Cancel");
    cancel->setToolTip("Cancel");
    connect(cancel, &QToolButton::clicked, this, [cancel, a] {
        cancel->setEnabled(false);
        activity_stop(a);
    });
    bar->setRange(0, 1000);
    bar->setTextVisible(false);
    bar->setAccessibleName(a->what);
    detail->setWordWrap(false);
    grid->setContentsMargins(8, 6, 4, 6);
    grid->setVerticalSpacing(3);
    grid->addWidget(what, 0, 0, 1, 2);
    grid->addWidget(bar, 1, 0);
    grid->addWidget(cancel, 1, 1);
    grid->addWidget(detail, 2, 0, 1, 2);
}

void Activity::update(const ActivityView *a)
{
    bar->setRange(0, a->part < 0 ? 0 : 1000);   /* nothing to it: just busy */
    if (a->part >= 0)
        bar->setValue(int(a->part * 1000));
    detail->setText(QString::fromUtf8(a->detail));
    if (a->file)
        setToolTip(QString::fromUtf8(a->file));
}

void front_activity_begin(ActivityView *a)
{
    QWidget *in = win->activities();
    auto *shown = new Activity(a);
    a->front = shown;
    in->layout()->addWidget(shown);
    in->show();
}

void front_activity_update(ActivityView *a)
{
    ((Activity *)a->front)->update(a);
}

void front_activity_end(ActivityView *a)
{
    QWidget *in = win->activities();
    auto *shown = (Activity *)a->front;
    in->layout()->removeWidget(shown);
    in->setVisible(in->layout()->count());
    delete shown;
}
