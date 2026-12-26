/* TuxFS - small building blocks for the Qt front end.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include <QIconEngine>
#include <QMimeDatabase>

#include "ui.h"

/* ---- between the shared part and Qt ---------------------------------------------------- */

QString take(char *text)
{
    const QString s = QString::fromUtf8(text);
    g_free(text);
    return s;
}

QString name_of(const char *path)
{
    return take(display_name(vault_path_name(path)));
}

static void call(gpointer func)
{
    (*(Func *)func)();
}

static void func_free(gpointer func, GClosure *closure)
{
    delete (Func *)func;
}

void on_signal(gpointer object, const char *signal, QObject *who, Func func)
{
    /* Swapped, the function comes first, whatever else the signal has. */
    const gulong id = g_signal_connect_data(object, signal, G_CALLBACK(call),
                                            new Func(std::move(func)), func_free,
                                            G_CONNECT_SWAPPED);
    g_object_ref(object);
    QObject::connect(who, &QObject::destroyed, [object, id] {
        g_signal_handler_disconnect(object, id);
        g_object_unref(object);
    });
}

struct Task {
    Func work, done;
};

void in_background(Func work, Func done)
{
    run_async([](gpointer t) { ((Task *)t)->work(); },
              [](gpointer t) {
                  std::unique_ptr<Task> task((Task *)t);
                  task->done();
              }, new Task{std::move(work), std::move(done)});
}

/* ---- icons ----------------------------------------------------------------------------- */

/* Our names, and those in the themes of KDE and others. */
static const struct {
    const char *own, *themed;
} icon_names[] = {
    {"add", "list-add"}, {"archive", "package-x-generic"}, {"audio", "audio-x-generic"},
    {"back", "go-previous"}, {"check", "dialog-ok-apply"}, {"close", ""},
    {"delete", "edit-delete"}, {"down", "go-down"}, {"eye", "password-show-on"},
    {"eye-off", "password-show-off"}, {"file", "application-octet-stream"},
    {"fit", "zoom-fit-best"}, {"folder", "folder"}, {"forward", "go-next"},
    {"fullscreen", "view-fullscreen"}, {"grid", "view-list-icons"},
    {"image", "image-x-generic"}, {"key", "password-copy"}, {"link", "link"},
    {"list", "view-list-details"}, {"lock", "object-locked"}, {"menu", "application-menu"},
    {"mount", "drive-harddisk-encrypted"}, {"mute", "audio-volume-muted"},
    {"next", "media-skip-forward"}, {"pause", "media-playback-pause"},
    {"pdf", "application-pdf"}, {"play", "media-playback-start"},
    {"previous", "media-skip-backward"}, {"repeat", "media-playlist-repeat"},
    {"repeat-one", "media-playlist-repeat-song"}, {"rotate-left", "object-rotate-left"},
    {"rotate-right", "object-rotate-right"}, {"save", "document-save"},
    {"search", "edit-find"}, {"settings", "configure"}, {"sidebar", "view-sidetree"},
    {"slideshow", "view-presentation"}, {"text", "text-x-generic"},
    {"unlock", "object-unlocked"}, {"up", "go-up"}, {"video", "video-x-generic"},
    {"volume", "audio-volume-high"}, {"warning", "data-warning"}, {"wrap", "text-wrap"},
    {"zoom-in", "zoom-in"}, {"zoom-out", "zoom-out"}};

/* One of ours, in the colour of the text around it. */
class OwnIcon : public QIconEngine {
public:
    explicit OwnIcon(const char *n) : name(n) {}
    QIconEngine *clone() const override { return new OwnIcon(*this); }
    QSize actualSize(const QSize &s, QIcon::Mode, QIcon::State) override
    {
        return {qMin(s.width(), s.height()), qMin(s.width(), s.height())};
    }
    void paint(QPainter *p, const QRect &r, QIcon::Mode mode, QIcon::State) override
    {
        p->drawPixmap(r, draw(r.size() * p->device()->devicePixelRatio(), mode));
    }
    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State) override
    {
        return draw(size, mode);
    }
private:
    QPixmap draw(QSize size, QIcon::Mode mode) const;
    QColor colour(QIcon::Mode mode) const;
    QByteArray name;
};

QColor OwnIcon::colour(QIcon::Mode mode) const
{
    const QPalette p = QGuiApplication::palette();
    return mode == QIcon::Disabled   ? p.color(QPalette::Disabled, QPalette::WindowText)
           : mode == QIcon::Selected ? p.color(QPalette::HighlightedText)
           : name == "folder"        ? p.color(QPalette::Highlight)
                                     : dimmed(p.color(QPalette::WindowText),
                                              p.color(QPalette::Window));
}

/* The only ones that are not among the files that both versions share. */
static QPixmap eye(int side, const QColor &c, bool crossed)
{
    QPixmap drawn(side, side);
    drawn.fill(Qt::transparent);
    QPainter p(&drawn);
    QPainterPath lids(QPointF(1, 8));
    lids.quadTo(8, 0, 15, 8);
    lids.quadTo(8, 16, 1, 8);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(side / 16.0, side / 16.0);
    p.setPen(QPen(c, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(lids);
    if (crossed)
        p.drawLine(3, 14, 13, 2);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QPointF(8, 8), 2.4, 2.4);
    return drawn;
}

QPixmap OwnIcon::draw(QSize size, QIcon::Mode mode) const
{
    return glyph(name, qMin(size.width(), size.height()), colour(mode));
}

QPixmap glyph(const QByteArray &name, int side, const QColor &c)
{
    const bool mirrored = QGuiApplication::isRightToLeft() &&
                          (name == "back" || name == "forward" || name == "sidebar");
    if (name.startsWith("eye"))
        return eye(side, c, name != "eye");
    const QString key = QStringLiteral("tuxfs %1 %2 %3 %4").arg(name).arg(side).arg(c.name())
                            .arg(mirrored);
    QPixmap found;
    if (QPixmapCache::find(key, &found))
        return found;
    int file = 16;
    for (int have : {24, 32, 48, 64, 128})
        if (file < side)
            file = have;
    QImage i(QStringLiteral(":/icons/%1x%1/tuxfs-%2-symbolic%3.symbolic.png").arg(file)
                 .arg(name, mirrored ? "-rtl" : ""));
    if (side != file)
        i = i.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    /* Not convertTo(): in Qt 6.4, painting then goes wrong. */
    i = i.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QPainter p(&i);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(i.rect(), c);
    p.end();
    found = QPixmap::fromImage(i);
    QPixmapCache::insert(key, found);
    return found;
}

QIcon icon(const char *name)
{
    for (const auto &i : icon_names)
        if (g_str_equal(i.own, name))   /* some themes have a red ball for closing */
            return *i.themed && QIcon::hasThemeIcon(i.themed) ? QIcon::fromTheme(i.themed)
                                                              : QIcon(new OwnIcon(name));
    return QIcon::fromTheme(name);              /* it can do without */
}

QIcon file_icon(FileKind kind, const QString &name)
{
    static const char *const own[] = {"folder", "image", "video", "audio", "text", "pdf",
                                      "archive", "link", "file"};
    static QHash<QString, QIcon> known;
    const qsizetype dot = name.lastIndexOf('.');
    const QString ending = dot < 1 || name.size() - dot > 12 ? QString()
                                                             : name.mid(dot).toLower();
    if (kind == FILE_FOLDER || kind == FILE_LINK)
        return icon(own[kind]);
    QIcon &i = known[own[kind] + ending];
    if (!i.isNull())
        return i;
    for (const QMimeType &t : QMimeDatabase().mimeTypesForFileName("x" + ending))
        for (const QString &n : {t.iconName(), t.genericIconName()})
            if (i.isNull() && QIcon::hasThemeIcon(n))
                i = QIcon::fromTheme(n);
    if (i.isNull())
        i = icon(own[kind]);
    return i;
}

/* If a theme does not have just this size, Qt may take a much smaller one that was drawn for
 * several pixels in place of one, as that comes closest. It would be tiny, and in the themes of
 * KDE only an outline. So this asks for the next larger one there is. */
QPixmap large_icon(const QIcon &i, int side, qreal k, QIcon::Mode mode)
{
    const int want = qRound(side * k);
    int best = 0;
    QPixmap p;
    for (const QSize &s : i.availableSizes())
        if (s.width() >= want && (!best || s.width() < best))
            best = s.width();
    /* Some themes follow the colours of the desktop. */
    const QString key = QStringLiteral("tuxfs large %1 %2 %3 %4 %5").arg(i.cacheKey()).arg(want)
                            .arg(mode).arg(QGuiApplication::palette().cacheKey())
                            .arg(QIcon::themeName());
    if (!QPixmapCache::find(key, &p)) {
        p = i.pixmap(QSize(1, 1) * (best ? best : want), 1.0, mode);
        if (!p.isNull() && qMax(p.width(), p.height()) != want)
            p = p.scaled(want, want, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        p.setDevicePixelRatio(k);
        QPixmapCache::insert(key, p);
    }
    p.setDevicePixelRatio(k);
    return p;
}

/* ---- texts ----------------------------------------------------------------------------- */

QColor dimmed(const QColor &text, const QColor &background)
{
    const auto mix = [](int a, int b) { return (a * 68 + b * 32) / 100; };
    return QColor(mix(text.red(), background.red()), mix(text.green(), background.green()),
                  mix(text.blue(), background.blue()));
}

/* Its colour goes with the palette, which can change at any time. */
class DimLabel : public QLabel {
public:
    explicit DimLabel(const QString &text) : QLabel(text) { recolour(); }
protected:
    void changeEvent(QEvent *e) override
    {
        QLabel::changeEvent(e);
        if (e->type() == QEvent::PaletteChange || e->type() == QEvent::ParentChange)
            recolour();
    }
private:
    void recolour()
    {
        const QPalette of = parentWidget() ? parentWidget()->palette()
                                           : QGuiApplication::palette();
        const QColor c = dimmed(of.color(QPalette::WindowText), of.color(QPalette::Window));
        if (palette().color(QPalette::WindowText) == c)
            return;
        QPalette p = palette();
        p.setColor(QPalette::WindowText, c);
        setPalette(p);
    }
};

QLabel *text_label(const QString &text, bool dim)
{
    QLabel *l = dim ? new DimLabel(text) : new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    return l;
}

/* Where the desktop has none, Qt gives us just any font, with no size set. */
QFont small_font(const QWidget *on)
{
    QFont f = QFontDatabase::systemFont(QFontDatabase::SmallestReadableFont);
    if (!(f.resolveMask() & QFont::SizeResolved)) {
        f = on->font();
        f.setPointSizeF(QFontInfo(f).pointSizeF() * 0.9);
    }
    return QFont(f, on);
}

QLabel *small_label(const QString &text)
{
    QLabel *l = text_label(text, true);
    l->setFont(small_font(l));
    return l;
}

QLabel *heading(const QString &text, double scale)
{
    QLabel *l = text_label(text);
    QFont f = l->font();
    f.setPointSizeF(f.pointSizeF() * scale);
    f.setBold(true);
    l->setFont(f);
    return l;
}

QString literal(QString text)
{
    return text.replace('&', "&&");
}

/* ---- keys ------------------------------------------------------------------------------ */

void set_keys(QAction *a, const char *keys)
{
    QList<QKeySequence> list;
    QString tip = a->text().remove("…").replace("&&", "&");
    for (const QString &k : QString(keys).split(' ', Qt::SkipEmptyParts))
        list << QKeySequence(QString(k).replace('_', ' '), QKeySequence::PortableText);
    if (!list.isEmpty())
        tip += QStringLiteral(" (%1)").arg(list[0].toString(QKeySequence::NativeText));
    a->setShortcuts(list);
    a->setToolTip(tip);
}

static bool last_was_key;

bool by_keyboard()
{
    return last_was_key;
}

void set_by_keyboard(bool now)
{
    last_was_key = now;
}

class ButtonKeys : public QObject {
protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (e->type() != QEvent::ShortcutOverride)
            return false;
        const int key = static_cast<QKeyEvent *>(e)->key();
        if (key == Qt::Key_Space || key == Qt::Key_Return || key == Qt::Key_Enter)
            e->accept();
        return e->isAccepted();
    }
};

void keys_for_buttons(QWidget *bar)
{
    static ButtonKeys keys;
    for (QToolButton *b : bar->findChildren<QToolButton *>()) {
        b->setFocusPolicy(Qt::TabFocus);
        b->installEventFilter(&keys);
    }
}

/* ---- message bars, a spinner, something that unfolds ----------------------------------- */

MessageBar::MessageBar(Tone t, const QString &text) : tone(t), label(text_label(text))
{
    const int side = style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this);
    auto *row = new QHBoxLayout(this);
    auto *sign = new QLabel;
    sign->setPixmap((t == Good ? icon("mount") : t == Warning ? icon("warning")
                                                              : icon("data-error"))
                        .pixmap(QSize(side, side), devicePixelRatioF()));
    row->setContentsMargins(12, 8, 8, 8);
    row->setSpacing(10);
    row->addWidget(sign);
    row->addWidget(label, 1);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
}

void MessageBar::setText(const QString &text)
{
    label->setText(text);
}

void MessageBar::addButton(const QString &text, Func func)
{
    auto *b = new QPushButton(text);
    connect(b, &QPushButton::clicked, this, std::move(func));
    layout()->addWidget(b);
}

QColor MessageBar::colour() const
{
    return tone == Good ? palette().color(QPalette::Highlight)
           : tone == Warning ? QColor(0xf6, 0x74, 0x00) : QColor(0xda, 0x44, 0x53);
}

void MessageBar::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    QColor edge = colour(), back = edge;
    back.setAlphaF(0.16f);
    edge.setAlphaF(0.55f);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(edge);
    p.setBrush(back);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
}

/* ---- short messages ------------------------------------------------------------------ */

Bubble::Bubble(QWidget *in) : QWidget(in), label(new QLabel)
{
    auto *all = new QVBoxLayout(this);
    all->setContentsMargins(SHADE + 18, SHADE + 11, SHADE + 18, SHADE + 11);
    all->addWidget(label);
    QFont f = font();
    f.setWeight(QFont::Medium);
    label->setFont(f);
    label->setWordWrap(true);
    label->setAlignment(Qt::AlignCenter);
    label->setTextFormat(Qt::PlainText);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    hide();
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, this, &QWidget::hide);
}

void Bubble::say(const QString &text)
{
    const QWidget *in = parentWidget();
    const QMargins m = layout()->contentsMargins();
    const int around = m.left() + m.right();
    const int most = qMin(in->width() - 2 * SHADE - around, 64 * fontMetrics().averageCharWidth());
    QPalette p = in->palette();
    p.setColor(QPalette::WindowText, in->palette().color(QPalette::Window));
    label->setPalette(p);
    label->setText(text);
    label->setFixedWidth(qMin(most, label->fontMetrics().horizontalAdvance(text) + 4));
    label->setFixedHeight(label->heightForWidth(label->width()));
    adjustSize();
    move((in->width() - width()) / 2, in->height() - height() - ABOVE);
    show();
    raise();
    timer.start(3000 + 40 * int(text.size()));
    QAccessibleEvent told(label, QAccessible::Alert);
    QAccessible::updateAccessibility(&told);
}

void Bubble::paintEvent(QPaintEvent *)
{
    const QPalette p = parentWidget()->palette();
    const QRectF r = QRectF(rect()).adjusted(SHADE, SHADE, -SHADE, -SHADE);
    QColor edge = p.color(QPalette::Window);
    const QColor paper = mix(p.color(QPalette::WindowText), edge, 0.9);
    QPainter to(this);
    to.setRenderHint(QPainter::Antialiasing);
    to.setPen(Qt::NoPen);
    for (int i = SHADE - 3; i > 0; i--) {   /* one on the other: darker towards the box */
        to.setBrush(QColor(0, 0, 0, 1 + (SHADE - i) * 3 / 4));
        to.drawRoundedRect(r.adjusted(-i, 3 - i, i, 3 + i), 8 + i, 8 + i);
    }
    edge.setAlpha(110);             /* for what is behind it and as bright */
    to.setPen(QPen(edge, 1));
    to.setBrush(paper);
    to.drawRoundedRect(r.adjusted(-0.5, -0.5, 0.5, 0.5), 8, 8);
}

Spinner::Spinner(int size, QWidget *parent) : QWidget(parent)
{
    setFixedSize(size, size);
    setAccessibleName("Please wait");
    setAttribute(Qt::WA_TransparentForMouseEvents);
}

void Spinner::paintEvent(QPaintEvent *)
{
    const int dots = 8;
    const qreal r = width() / 9.0, out = width() / 2.0 - r;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.translate(rect().toRectF().center());
    p.rotate(360.0 / dots * (step % dots));
    for (int i = 0; i < dots; i++) {
        QColor c = palette().color(foregroundRole());
        c.setAlphaF(0.15f + 0.75f * (float)i / dots);
        p.setBrush(c);
        p.drawEllipse(QPointF(0, -out), r, r);
        p.rotate(360.0 / dots);
    }
}

Unfolder::Unfolder(const QString &title)
{
    setText(title);
    setCheckable(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize Unfolder::sizeHint() const
{
    return fontMetrics().size(Qt::TextSingleLine, text()) + QSize(38, 14);
}

void Unfolder::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const QColor colour = palette().color(QPalette::Active, QPalette::WindowText);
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
    draw_chevron(&p, place(6, 14), isChecked() ? 2 : isRightToLeft() ? 3 : 1, colour, 3.5);
    p.setPen(colour);
    p.drawText(place(26, width() - 30),
               int(QStyle::visualAlignment(layoutDirection(), Qt::AlignLeft)) |
                   Qt::AlignVCenter | Qt::TextSingleLine, text());
}

Bar::Bar(int around, int at_ends) : margin(around), more(at_ends)
{
    setContextMenuPolicy(Qt::PreventContextMenu);
    fill();
}

/* Not with its margins: Qt 6.4 mixes up those beside it and those above. */
void Bar::fill()
{
    if (!more)
        return;
    auto *w = new QWidget;
    w->setFixedWidth(more);
    addWidget(w);
}

void Bar::finish()
{
    fill();
    keys_for_buttons(this);
}

/* Qt takes its own margins again whenever something about the style changes. */
bool Bar::event(QEvent *e)
{
    const bool known = QToolBar::event(e);
    const QMargins wanted(margin, margin, margin, margin);
    if (e->type() != QEvent::Paint && layout()->contentsMargins() != wanted)
        layout()->setContentsMargins(wanted);
    return known;
}

/* ---- choices --------------------------------------------------------------------------- */

#define CARD_PAD 14

OptionCard::OptionCard(const QString &title, const QString &text) : QRadioButton(title), about(text)
{
    QSizePolicy how(QSizePolicy::Expanding, QSizePolicy::Minimum, QSizePolicy::RadioButton);
    how.setHeightForWidth(true);
    setSizePolicy(how);
    setAccessibleDescription(text);
    setAttribute(Qt::WA_Hover);
    /* All at the same width, whatever their texts are. */
    setMinimumWidth(24 * fontMetrics().averageCharWidth());
}

QRect OptionCard::inside(int w) const
{
    const int sign = style()->pixelMetric(QStyle::PM_ExclusiveIndicatorWidth, nullptr, this);
    return QRect(CARD_PAD + sign + 10, CARD_PAD, w - 2 * CARD_PAD - sign - 10, 10000);
}

int OptionCard::heightForWidth(int w) const
{
    const QRect r = inside(w);
    return 2 * CARD_PAD + fontMetrics().height() + 4 +
           QFontMetrics(small_font(this)).boundingRect(r, Qt::TextWordWrap, about).height();
}

QSize OptionCard::sizeHint() const
{
    const int w = 34 * fontMetrics().averageCharWidth();
    return QSize(w, heightForWidth(w));
}

void OptionCard::paintEvent(QPaintEvent *)
{
    QStylePainter p(this);
    QStyleOptionButton o;
    initStyleOption(&o);
    const QPalette &c = palette();
    const QColor text = c.color(QPalette::WindowText), ground = c.color(QPalette::Window);
    const QColor accent = c.color(QPalette::Active, QPalette::Highlight);
    const bool on = isChecked(), keys = o.state & QStyle::State_HasFocus &&
                                       o.state & QStyle::State_KeyboardFocusChange;
    QRect r = inside(width());
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(on || keys ? accent : mix(text, ground, underMouse() ? 0.4 : 0.22),
                  on || keys ? 1.6 : 1));
    p.setBrush(on ? mix(accent, ground, 0.14) : mix(text, ground, underMouse() ? 0.07 : 0.03));
    p.drawRoundedRect(rect().toRectF().adjusted(1, 1, -1, -1), 8, 8);
    if (keys) {                     /* the one that is chosen has such an edge anyway */
        p.setPen(QPen(mix(text, ground, 0.75), 1, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(rect().toRectF().adjusted(5, 5, -5, -5), 5, 5);
    }

    const int side = style()->pixelMetric(QStyle::PM_ExclusiveIndicatorWidth, &o, this);
    const int line = fontMetrics().height();
    QStyleOptionButton sign = o;
    sign.state &= ~QStyle::State_HasFocus;
    sign.rect = QStyle::visualRect(layoutDirection(), rect(),
                                   QRect(CARD_PAD, r.y() + (line - side) / 2, side, side));
    p.drawPrimitive(QStyle::PE_IndicatorRadioButton, sign);
    QFont bold = font();
    bold.setWeight(QFont::DemiBold);
    p.setFont(bold);
    p.setPen(text);
    const int lead = int(QStyle::visualAlignment(layoutDirection(), Qt::AlignLeft));
    r = QStyle::visualRect(layoutDirection(), rect(), r);
    p.drawText(QRect(r.x(), r.y(), r.width(), line), lead | Qt::AlignVCenter,
               this->text().remove('&'));
    p.setFont(small_font(this));
    p.setPen(dimmed(text, ground));
    p.drawText(QRect(r.x(), r.y() + line + 4, r.width(), height() - line - 2 * CARD_PAD + 6),
               lead | Qt::AlignTop | Qt::TextWordWrap, about);
}

LinkButton::LinkButton(const QString &text) : QPushButton(text)
{
    setCursor(Qt::PointingHandCursor);
    setAutoDefault(false);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize LinkButton::sizeHint() const
{
    return fontMetrics().size(Qt::TextShowMnemonic, text()) + QSize(16, 10);
}

void LinkButton::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    QFont f = font();
    f.setUnderline(underMouse() || hasFocus());
    p.setFont(f);
    p.setPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled,
                             isEnabled() ? QPalette::Link : QPalette::WindowText));
    p.drawText(rect(), Qt::AlignCenter | Qt::TextShowMnemonic, text());
}

Expander::Expander(const QString &title, QWidget *contents)
{
    auto *all = new QVBoxLayout(this);
    auto *b = new Unfolder(title);
    connect(b, &QToolButton::toggled, contents, &QWidget::setVisible);
    all->setContentsMargins(0, 0, 0, 0);
    all->addWidget(b);
    all->addWidget(contents);
    contents->hide();
}

/* ---- fields and texts ------------------------------------------------------------------ */

void wipe(QLineEdit *field)
{
    QString last = field->text();               /* shares its memory with the field */
    const int typed = 2 * int(last.size()) + 32;
    field->setText({});
    last.fill(QChar(0));
    const QSignalBlocker quiet(field);
    field->insert(QString(typed, ' '));         /* over the steps that could be undone */
    field->setText({});
}

PasswordEdit::PasswordEdit()
{
    setEchoMode(Password);
    setInputMethodHints(Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText |
                        Qt::ImhNoAutoUppercase);
    QAction *peek = addAction(icon("eye"), TrailingPosition);
    peek->setCheckable(true);
    peek->setText("Show the password");
    peek->setToolTip(peek->text());
    connect(peek, &QAction::toggled, this, [this, peek](bool on) {
        setEchoMode(on ? Normal : Password);
        peek->setIcon(icon(on ? "eye-off" : "eye"));
    });
    connect(this, &QLineEdit::textChanged, peek,
            [peek](const QString &text) { peek->setVisible(!text.isEmpty()); });
    peek->setVisible(false);
}

PasswordEdit::~PasswordEdit()
{
    const QSignalBlocker quiet(this);
    wipe(this);
}

QVariant PasswordEdit::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImSurroundingText:
    case Qt::ImCurrentSelection:
    case Qt::ImTextBeforeCursor:
    case Qt::ImTextAfterCursor:
        return QString();
    default:
        return QLineEdit::inputMethodQuery(query);
    }
}

/* Not as Qt does it: that would make normal spaces of those that do not break. */
QMimeData *SecretText::createMimeDataFromSelection() const
{
    return secret_mime(plain(textCursor().selectedText()), owner);
}

QString SecretText::plain(QString text) const
{
    return text.replace(QChar::ParagraphSeparator, '\n');
}

FindBar::FindBar(const QString &hint, QWidget *w, Find func)
    : field(new QLineEdit), found(small_label()), content(w), find(std::move(func))
{
    auto *row = new QHBoxLayout(this);
    const auto button = [this, row](const char *sign, const QString &name, Func press) {
        auto *b = new QToolButton;
        b->setIcon(icon(sign));
        b->setAccessibleName(name);
        b->setToolTip(name);
        b->setAutoRaise(true);
        connect(b, &QToolButton::clicked, this, std::move(press));
        row->addWidget(b);
    };
    row->setContentsMargins(12, 6, 12, 6);
    row->setSpacing(6);
    row->addWidget(field, 1);
    row->addWidget(found);
    found->setWordWrap(false);
    field->setPlaceholderText(hint);
    field->setAccessibleName(hint);
    field->setClearButtonEnabled(true);
    button("up", "Previous (Shift+F3)", [this] { step(-1); });
    button("down", "Next (F3)", [this] { step(1); });
    button("close", "Close", [this] { close(); });
    keys_for_buttons(this);
    connect(field, &QLineEdit::textChanged, this, [this] { step(0); });
    connect(field, &QLineEdit::returnPressed, this, [this] { step(1); });
    hide();
}

void FindBar::open()
{
    const bool again = isHidden();
    show();
    field->setFocus();
    field->selectAll();
    if (again && !field->text().isEmpty())
        step(0);                                /* for what is still in the field */
}

void FindBar::close()
{
    hide();
    find({}, 0);
    content->setFocus();
}

/* With the keyboard elsewhere, the key for it is meant to get there. */
void FindBar::toggle()
{
    if (isVisible() && isAncestorOf(QApplication::focusWidget()))
        close();
    else
        open();
}
