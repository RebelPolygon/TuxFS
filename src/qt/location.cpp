/* TuxFS - where the page that is shown is: as buttons or, for typing, as text.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

#define LONGEST 28                  /* letters of a name */

/* One of the folders. Files can be dropped there. */
class Crumb : public QToolButton {
public:
    Crumb(LocationBar *in, TfVault *v, const QString &name, const QByteArray &to)
        : QToolButton(in), bar(in), tv(v), path(to)
    {
        const QFontMetrics fm(font());
        setText(literal(fm.elidedText(name, Qt::ElideMiddle, LONGEST * fm.averageCharWidth())));
        setAccessibleName(name);
        setAutoRaise(true);
        setCursor(Qt::ArrowCursor);
        setAcceptDrops(true);
        setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        setAttribute(Qt::WA_Hover);
        connect(this, &QToolButton::clicked, this, [this] {
            if (!path.isEmpty())
                bar->go(path, QGuiApplication::keyboardModifiers() & Qt::ControlModifier);
        });
        QToolButton::show();
    }
    /* Nothing but the text and a little space, so that the arrows are right between them. */
    QSize sizeHint() const override
    {
        const int sign = icon().isNull() ? 0 : ICON + GAP;
        return QSize(sign + fontMetrics().size(Qt::TextShowMnemonic, text()).width() + 2 * GAP,
                     fontMetrics().height() + 8);
    }
protected:
    enum { ICON = 16, GAP = 7 };
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        const int sign = icon().isNull() ? 0 : ICON + GAP;
        const auto place = [this](int x, int w) {
            return QStyle::visualRect(layoutDirection(), rect(), QRect(x, 0, w, height()));
        };
        draw_row(&p, rect(), palette(), false, underMouse() || isDown(), true);
        if (hasFocus() && by_keyboard()) {
            QStyleOptionFocusRect o;
            o.initFrom(this);
            o.state |= QStyle::State_KeyboardFocusChange;
            style()->drawPrimitive(QStyle::PE_FrameFocusRect, &o, &p, this);
        }
        if (sign)
            icon().paint(&p, place(GAP, ICON), Qt::AlignCenter);
        p.setPen(palette().color(QPalette::Active, QPalette::Text));
        p.drawText(place(GAP + sign, width() - sign - 2 * GAP + 2),
                   int(QStyle::visualAlignment(layoutDirection(), Qt::AlignLeft)) |
                       Qt::AlignVCenter | Qt::TextShowMnemonic, text());
    }
    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::MiddleButton && !path.isEmpty())
            bar->go(path, true);
        else
            QToolButton::mouseReleaseEvent(e);
    }
    void dragEnterEvent(QDragEnterEvent *e) override
    {
        dragMoveEvent(e);
        e->accept();                /* or the next moves would not come */
    }
    void dragMoveEvent(QDragMoveEvent *e) override
    {
        const Qt::DropAction a = drop_action(e, tv, path.isEmpty() ? nullptr : path.data());
        setDown(a != Qt::IgnoreAction);
        e->setDropAction(a);
        e->setAccepted(a != Qt::IgnoreAction);
    }
    void dragLeaveEvent(QDragLeaveEvent *) override { setDown(false); }
    void dropEvent(QDropEvent *e) override
    {
        setDown(false);
        take_drop(e, tv, path.isEmpty() ? nullptr : path.data());
    }
private:
    LocationBar *const bar;
    const Ref<TfVault> tv;
public:
    const QByteArray path;          /* empty: it leads nowhere */
};

LocationBar::LocationBar() : more(new QToolButton(this)), field(new QLineEdit(this))
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setCursor(Qt::IBeamCursor);
    setAccessibleName("Location");
    more->setText("…");
    more->setAccessibleName("Folders above");
    more->setToolTip("Folders above");
    more->setAutoRaise(true);
    more->setCursor(Qt::ArrowCursor);
    connect(more, &QToolButton::clicked, this, [this] { showMore(); });
    field->hide();
    field->setAccessibleName("Location");
    field->installEventFilter(this);
    connect(field, &QLineEdit::returnPressed, this, [this] { entered(); });
}

void LocationBar::show(Page *p)
{
    const bool inside = p->kind == Page::Files || p->kind == Page::File;
    const QByteArray now = p->tv ? QByteArray(p->tv->name) + '\n' + p->path + '\n' +
                                       (!p->tv->vault ? "0" : p->tv->mount ? "2" : "1") +
                                       p->title().toUtf8()
                                 : QByteArray();
    if (page == p && now == shown)
        return;
    page = p;
    shown = now;
    stopEditing();
    for (Crumb *c : std::exchange(crumbs, {})) {
        c->hide();
        c->deleteLater();           /* this may be what was clicked */
    }
    if (p->tv) {
        crumbs << new Crumb(this, p->tv, QString::fromUtf8(p->tv->name), inside ? "/" : "");
        crumbs[0]->setIcon(vault_icon(p->tv));
    }
    for (qsizetype from = 1, end; inside && from < p->path.size(); from = end + 1) {
        end = p->path.indexOf('/', from);
        if (end < 0)
            end = p->path.size();
        const bool file = p->kind == Page::File && end == p->path.size();
        /* The title of a file also tells whether something is not saved. */
        const QString name = file ? p->title()
                                  : take(display_name(p->path.mid(from, end - from)));
        crumbs << new Crumb(this, p->tv, name, file ? QByteArray() : p->path.left(end));
    }
    if (!crumbs.isEmpty()) {
        QFont bold = font();
        bold.setBold(true);
        crumbs.last()->setFont(bold);
    }
    arrange();
}

/* What does not fit is left out at the beginning. */
void LocationBar::arrange()
{
    const int gap = 12, pad = 4, h = height() - 6;
    const int dots = more->sizeHint().width() + gap;
    const auto place = [this](int x, int y, int w, int high) {
        return QStyle::visualRect(layoutDirection(), rect(), QRect(x, y, w, high));
    };
    int first = int(crumbs.size()), free = width() - 2 * pad, x = pad;
    field->setGeometry(rect());
    arrows.clear();
    while (first > 0) {
        const int w = crumbs[first - 1]->sizeHint().width() + gap;
        if (w > free - (first > 1 ? dots : 0) && first < crumbs.size())
            break;
        free -= w;
        first--;
    }
    more->setVisible(first > 0 && !field->isVisibleTo(this));
    if (first > 0) {
        more->setGeometry(place(x, 3, dots - gap, h));
        x += dots - gap;
    }
    for (int i = 0; i < crumbs.size(); i++) {
        crumbs[i]->setVisible(i >= first && !field->isVisibleTo(this));
        if (i < first)
            continue;
        if (i > 0) {
            arrows << place(x, height() / 2 - gap / 2, gap, gap);
            x += gap;
        }
        const int w = qMin(crumbs[i]->sizeHint().width(), qMax(20, width() - pad - x));
        crumbs[i]->setGeometry(place(x, 3, w, h));
        x += w;
    }
    update();
}

void LocationBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    QStyleOptionFrame frame;
    frame.initFrom(this);
    frame.lineWidth = style()->pixelMetric(QStyle::PM_DefaultFrameWidth, &frame, field);
    frame.state |= QStyle::State_Sunken;
    style()->drawPrimitive(QStyle::PE_PanelLineEdit, &frame, &p, field);
    if (field->isVisible())
        return;
    const QColor colour = mix(palette().color(QPalette::Active, QPalette::Text),
                              palette().color(QPalette::Base), 0.55);
    for (const QRect &r : arrows)
        draw_chevron(&p, r, isRightToLeft() ? 3 : 1, colour, 3.5);
}

void LocationBar::showMore()
{
    auto *m = new QMenu(this);
    m->setAttribute(Qt::WA_DeleteOnClose);
    for (const Crumb *c : crumbs)
        if (!c->isVisible())
            connect(m->addAction(icon("folder"), literal(c->accessibleName())),
                    &QAction::triggered, this, [this, to = c->path] { go(to, false); });
    m->popup(more->mapToGlobal(QPoint(0, more->height())));
}

/* ---- typing ---------------------------------------------------------------------------- */

void LocationBar::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton)
        edit();
}

void LocationBar::edit()
{
    if (!page || !page->vault)
        return;
    field->setText(take(display_name(page->path)));
    field->setModified(false);
    field->show();
    arrange();
    field->raise();
    field->setFocus();
    field->selectAll();
}

bool LocationBar::stopEditing()
{
    if (!field->isVisibleTo(this))
        return false;
    field->hide();
    arrange();
    return true;
}

bool LocationBar::eventFilter(QObject *o, QEvent *e)
{
    if (o == field && e->type() == QEvent::FocusOut &&
        static_cast<QFocusEvent *>(e)->reason() != Qt::PopupFocusReason)
        stopEditing();
    return QWidget::eventFilter(o, e);
}

void LocationBar::entered()
{
    struct Look {
        Vault *vault;
        QByteArray path;
        struct stat st;
        int result;
    };
    const QByteArray typed = field->text().toUtf8();
    const bool changed = field->isModified() && !typed.isEmpty();
    stopEditing();
    page->takeFocus();
    if (!changed)
        return;
    g_autofree char *here = page->kind == Page::File ? vault_path_parent(page->path)
                                                     : g_strdup(page->path);
    g_autofree char *path = g_canonicalize_filename(typed, here);
    auto look = std::make_shared<Look>(Look{vault_ref(page->vault), path, {}, 0});
    in_background(
        [look] { look->result = vault_stat(look->vault, look->path, &look->st); },
        [this, look, typed, asked = page] {
            const QByteArray name = look->path;
            vault_unref(look->vault);
            if (!asked || asked != page)
                return;
            if (look->result) {
                g_autofree char *shown_name = display_name(name);
                if (look->result == -ENOENT || look->result == -ENOTDIR)
                    ::toast("There is no “%s” in this vault", shown_name);
                else
                    ::toast("“%s” cannot be opened: %s", shown_name, error_text(look->result));
                edit();                         /* so that it can be corrected */
                field->setText(QString::fromUtf8(typed));
                field->selectAll();
                field->setModified(true);
                return;
            }
            g_autofree char *parent = vault_path_parent(name);
            if (S_ISDIR(look->st.st_mode))
                asked->goTo(name);
            else
                asked->goTo(parent, name);
        });
}

/* Within the tab that is shown: it is the place of that one that is told here. */
void LocationBar::go(const QByteArray &dir, bool in_new_tab)
{
    if (page && in_new_tab)
        win->openTab(page->tv, dir, true);
    else if (page)
        page->goTo(dir);
}
