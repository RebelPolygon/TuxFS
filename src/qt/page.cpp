/* TuxFS - what a tab shows, and what all viewers have in common.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

Page::Page(Kind k, TfVault *v, const char *p)
    : kind(k), tv(v), vault(v && v->vault ? vault_ref(v->vault) : nullptr), path(p)
{
    if (v)
        on_signal(v, "changed", this, [this] { win->follow(tv); });
}

Page::~Page()
{
    if (vault)
        vault_unref(vault);
}

QString Page::title() const
{
    return tv ? QString::fromUtf8(tv->name) : QStringLiteral("TuxFS");
}

QIcon Page::icon() const
{
    return tv ? vault_icon(tv) : QApplication::windowIcon();
}

/* Like in Dolphin, the window goes with its last tab. */
void Page::close()
{
    if (win->pages(nullptr).size() == 1)
        win->close();
    else
        win->remove(this);
}

/* ---- viewers --------------------------------------------------------------------------- */

Viewer::Viewer(TfVault *v, FileKind k, const char *p)
    : Page(File, v, p), bar(new Bar(5, 3)), file_kind(k)
{
    const int side = style()->pixelMetric(QStyle::PM_ToolBarIconSize, nullptr, this);
    bar->setIconSize(QSize(side, side));
}

Viewer::~Viewer()
{
    delete under;
}

QString Viewer::title() const
{
    return name_of(path);
}

QIcon Viewer::icon() const
{
    return file_icon(file_kind, title());
}

bool Viewer::can(Command what) const
{
    return what == BACK || what == UP || what == NEW_TAB;
}

void Viewer::run(Command what)
{
    g_autofree char *dir = vault_path_parent(path);
    if (what == BACK || what == UP)
        back();
    else if (what == NEW_TAB)
        win->openTab(tv, dir, false);
}

void Viewer::back()
{
    settle([this] { giveUp(); });
}

/* There is nothing to show. In a tab of its own, that is not worth a second look at the
 * folder. */
void Viewer::failed()
{
    if (under || win->pages(nullptr).size() == 1)
        giveUp();
    else if (tv->vault == vault)
        win->remove(this);
}

/* The folder comes back as it was, also if it shows the results of a search. */
void Viewer::giveUp()
{
    if (tv->vault != vault)         /* it was locked: MainWindow::follow() is at it */
        return;
    g_autofree char *dir = vault_path_parent(path);
    const QByteArray last = path;
    FolderPage *files = std::exchange(under, nullptr);
    const bool same = files;
    if (!files)
        files = new FolderPage(tv, dir, path);
    win->endFullScreen();
    win->replace(this, files);      /* this is gone soon */
    if (same)
        files->select(last);
}

void Viewer::goTo(const QByteArray &dir, const QByteArray &select)
{
    settle([this, dir, select] {
        if (tv->vault != vault)
            return;
        FolderPage *files = std::exchange(under, nullptr);
        const bool same = files;
        QByteArray child = select;
        if (child.isEmpty() && vault_path_within(path, dir)) {
            const qsizetype end = path.indexOf('/', dir == "/" ? 1 : dir.size() + 1);
            child = end < 0 ? path : path.left(end);        /* the way down to this file */
        }
        if (!files)
            files = new FolderPage(tv, dir, child);
        win->endFullScreen();
        win->replace(this, files);
        if (same && files->path == dir)
            files->select(child);
        else if (same)
            files->goTo(dir, child);
    });
}

/* The only tab stays: with it would go the window, and nobody expects that of closing a
 * file. */
void Viewer::close()
{
    settle([this] {
        if (win->pages(nullptr).size() == 1) {
            giveUp();
        } else {
            win->endFullScreen();
            win->remove(this);
        }
    });
}

/* The folder below it is not among the tabs meanwhile. */
void Viewer::settingsChanged()
{
    if (under)
        under->settingsChanged();
}

QAction *Viewer::act(const char *sign, const QString &text, const char *keys, Func func)
{
    auto *a = new QAction(::icon(sign), text, this);
    set_keys(a, keys);
    a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    connect(a, &QAction::triggered, this, std::move(func));
    addAction(a);
    return a;
}

/* ---- pictures and films ---------------------------------------------------------------- */

#define HIDE_SECONDS 3

StageViewer::StageViewer(TfVault *v, FileKind k, const char *p) : Viewer(v, k, p)
{
    rest.setSingleShot(true);
    rest.setInterval(HIDE_SECONDS * 1000);
    connect(&rest, &QTimer::timeout, this, [this] {
        const QWidget *focus = QApplication::focusWidget();
        /* underMouse() would not notice that they were moved away from under it */
        const QPoint at = controls->mapFromGlobal(QCursor::pos());
        /* Not under the pointer, not while a menu is open, and not when somebody uses the
         * keyboard to press buttons. */
        if (controls->rect().contains(at) || QApplication::activePopupWidget() ||
            (focus && controls->isAncestorOf(focus))) {
            rest.start();
            return;
        }
        controls->hide();
        stage->setCursor(Qt::BlankCursor);
    });
}

void StageViewer::setStage(QWidget *s, QWidget *c, bool top)
{
    stage = s;
    controls = c;
    at_top = top;
    stage->setParent(this);
    controls->setParent(this);
    edge = new Line(Qt::Horizontal);
    edge->setParent(controls);
    controls->setAutoFillBackground(true);
    controls->setBackgroundRole(QPalette::Window);
    stage->setFocusPolicy(Qt::StrongFocus);
    stage->setMouseTracking(true);
    stage->installEventFilter(this);
    arrange();
}

void StageViewer::arrange()
{
    if (!stage)
        return;
    const int h = controls->sizeHint().height(), over = full ? 0 : h;
    controls->setGeometry(0, at_top ? 0 : height() - h, width(), h);
    stage->setGeometry(0, at_top ? over : 0, width(), height() - over);
    controls->raise();
    edge->setGeometry(0, at_top ? h - 1 : 0, width(), 1);
    edge->raise();
}

void StageViewer::wake()
{
    controls->show();
    stage->unsetCursor();
    if (full && may_hide)
        rest.start();
    else
        rest.stop();
}

void StageViewer::mayHide(bool may)
{
    may_hide = may;
    wake();
}

void StageViewer::fullScreenChanged(bool on)
{
    full = on;
    arrange();
    wake();
}

bool StageViewer::eventFilter(QObject *o, QEvent *e)
{
    if (o == stage && e->type() == QEvent::MouseMove) {
        /* Some of them come without any movement, when something changes below. */
        const QPoint now = static_cast<QMouseEvent *>(e)->globalPosition().toPoint();
        if ((now - pointer).manhattanLength() > 1)
            wake();
        pointer = now;
    } else if (o == stage && e->type() == QEvent::KeyPress &&
               static_cast<QKeyEvent *>(e)->key() == Qt::Key_Tab) {
        wake();
    }
    return Viewer::eventFilter(o, e);
}
