/* TuxFS - what is copied, cut and dragged, out of a vault and into it.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Which files these are and what becomes of them is known to app/transfer.c. */
#include "ui.h"

/* ---- the clipboard --------------------------------------------------------------------- */

static void mark_secret(QMimeData *m)
{
    m->setData("x-kde-passwordManagerHint", "secret");
}

class SecretMime : public QMimeData {
public:
    explicit SecretMime(const void *from) : owner(from) { mark_secret(this); }
    const void *const owner;
};

QMimeData *secret_mime(const QString &text, const void *owner)
{
    auto *m = new SecretMime(owner);
    m->setText(text);
    return m;
}

/* Files of a vault. Other programs only get something if they could see it anyway. */
class ParcelMime : public QMimeData {
public:
    explicit ParcelMime(Parcel *p) : parcel(p)
    {
        g_auto(GStrv) outside = parcel_outside(p);
        QList<QUrl> urls;
        for (int i = 0; outside && outside[i]; i++)
            urls << QUrl::fromLocalFile(QFile::decodeName(outside[i]));
        setData("application/x-tuxfs-files", "1");
        mark_secret(this);
        if (!urls.isEmpty())
            setUrls(urls);
    }
    ~ParcelMime() override { parcel_unref(parcel); }
    Parcel *const parcel;
};

QMimeData *parcel_mime(Parcel *p)
{
    return new ParcelMime(p);
}

Parcel *parcel_in(const QMimeData *m)
{
    const auto *p = dynamic_cast<const ParcelMime *>(m);
    return p ? p->parcel : nullptr;
}

void copy_secret(const QString &text, const void *owner, int seconds)
{
    static QTimer timer;
    timer.disconnect();
    timer.setSingleShot(true);
    if (seconds) {
        QObject::connect(&timer, &QTimer::timeout, [owner] { clipboard_forget(owner); });
        timer.start(seconds * 1000);
    }
    QGuiApplication::clipboard()->setMimeData(secret_mime(text, owner));
}

void clipboard_forget(const void *owner)
{
    QClipboard *c = QGuiApplication::clipboard();
    for (QClipboard::Mode mode : {QClipboard::Clipboard, QClipboard::Selection}) {
        if (mode == QClipboard::Selection && !c->supportsSelection())
            continue;
        const QMimeData *m = c->mimeData(mode);
        const auto *text = dynamic_cast<const SecretMime *>(m);
        const Parcel *files = parcel_in(m);
        if ((text && text->owner == owner) || (files && files->vault == owner))
            c->clear(mode);
    }
}

/* ---- dragging and dropping ------------------------------------------------------------- */

GSList *files_in(const QMimeData *m)
{
    GSList *files = nullptr;
    for (const QUrl &u : m->urls())
        files = g_slist_prepend(files, g_file_new_for_uri(u.toEncoded().constData()));
    return g_slist_reverse(files);
}

Qt::DropAction drop_action(const QDropEvent *e, TfVault *to, const char *dest)
{
    const Parcel *p = parcel_in(e->mimeData());
    bool move = e->possibleActions() & Qt::MoveAction &&
                !(e->modifiers() & Qt::ControlModifier);
    if (!dest || !to->vault || vault_read_only(to->vault))
        return Qt::IgnoreAction;
    if (!p)                                     /* importing never deletes the original */
        return e->mimeData()->hasUrls() ? Qt::CopyAction : Qt::IgnoreAction;
    return !parcel_fits(p, to, dest, &move) ? Qt::IgnoreAction
           : move ? Qt::MoveAction : Qt::CopyAction;
}

void take_drop(QDropEvent *e, TfVault *to, const char *dest)
{
    const Qt::DropAction a = drop_action(e, to, dest);
    if (a == Qt::IgnoreAction) {
        e->ignore();
        return;
    }
    e->setDropAction(a);
    e->accept();
    if (const Parcel *p = parcel_in(e->mimeData())) {
        parcel_deliver(p, to, dest, a == Qt::MoveAction, false);
        return;
    }
    GSList *files = files_in(e->mimeData());
    files_import(to, files, dest);
    g_slist_free_full(files, g_object_unref);
}

static QPixmap drag_picture(QWidget *from, const QIcon &sign, const QString &label)
{
    const QFontMetrics fm = from->fontMetrics();
    const QString text = fm.elidedText(label, Qt::ElideMiddle, 40 * fm.averageCharWidth());
    const int side = from->style()->pixelMetric(QStyle::PM_LargeIconSize, nullptr, from);
    const QSize size(side + fm.horizontalAdvance(text) + 20, side + 8);
    const qreal k = from->devicePixelRatioF();
    QPixmap out(size * k);
    out.setDevicePixelRatio(k);
    out.fill(Qt::transparent);
    QPainter p(&out);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(from->palette().color(QPalette::Highlight), 1));
    p.setBrush(from->palette().color(QPalette::Base));
    p.drawRoundedRect(QRectF(QPointF(), size).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
    p.drawPixmap(4, 4, large_icon(sign, side, k));
    p.setPen(from->palette().color(QPalette::Text));
    p.drawText(QRect(side + 10, 0, size.width(), size.height()), Qt::AlignVCenter, text);
    return out;
}

/* A drag has an event loop of its own, in which a vault can get locked. The page it started
 * from is still at work then, further up. */
static int dragging;
static QList<QPointer<QWidget>> disposed;

void dispose(QWidget *w)
{
    w->hide();
    if (dragging)
        disposed << w;
    else
        w->deleteLater();
}

void drag_out(QWidget *from, QMimeData *m, const QIcon &sign, const QString &label,
              Qt::DropActions actions)
{
    auto *d = new QDrag(from);
    d->setMimeData(m);
    d->setPixmap(drag_picture(from, sign, label));
    d->setHotSpot(QPoint(-14, -10));
    dragging++;
    d->exec(actions, actions & Qt::MoveAction ? Qt::MoveAction : Qt::CopyAction);
    if (--dragging)
        return;
    for (const QPointer<QWidget> &w : std::exchange(disposed, {}))
        if (w)
            w->deleteLater();
}
