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
void Page::leave()
{
    if (win->pages(nullptr).size() == 1)
        win->close();
    else
        win->remove(this);
}

/* ---- viewers --------------------------------------------------------------------------- */

Viewer::Viewer(FolderPage *files, FileKind k, const char *p)
    : Page(File, files->tv, p), from(files), bar(new QToolBar), file_kind(k)
{
    const int side = style()->pixelMetric(QStyle::PM_ToolBarIconSize, nullptr, this);
    bar->setIconSize(QSize(side, side));
    bar->setContextMenuPolicy(Qt::PreventContextMenu);
}

QString Viewer::title() const
{
    return name_of(path);
}

QIcon Viewer::icon() const
{
    return file_icon(file_kind, title());
}

void Viewer::leave()
{
    g_autofree char *dir = vault_path_parent(path);
    FolderPage *files = from ? from.data() : win->folderOf(tv, dir);
    const QByteArray last = path;
    const bool shown = win->current() == this;
    if (!files && win->pages(nullptr).size() == 1) {
        files = new FolderPage(tv, dir, path);
        win->add(files, this);
    }
    win->endFullScreen();
    win->remove(this);
    if (files && shown) {
        win->bring(files);
        files->select(last);
    }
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

StageViewer::StageViewer(FolderPage *files, FileKind k, const char *p) : Viewer(files, k, p)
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
