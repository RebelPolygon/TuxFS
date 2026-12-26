/* TuxFS - how the Qt version looks where the desktop has no style of its own for it.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * KDE's "Breeze" is only there if a package of the same system brings it, so an AppImage
 * would look like Qt from ten years ago, and in dark colours boxes and fields would have no
 * edges that one can see. This is flat, has more space, and takes all colours from the
 * desktop. What both have in common, the lists above all, is drawn here as well. */
#include <QProxyStyle>
#include <QStyleFactory>

#include "ui.h"

#define ROUND 6                     /* corners */

/* ======================================================================== */
/* Colours, and what is drawn with them everywhere                           */
/* ======================================================================== */

QColor mix(const QColor &a, const QColor &b, double part)
{
    const auto one = [part](int x, int y) { return int(x * part + y * (1 - part) + 0.5); };
    return QColor(one(a.red(), b.red()), one(a.green(), b.green()), one(a.blue(), b.blue()));
}

static QColor faint(QColor c, double alpha)
{
    c.setAlphaF(float(alpha));
    return c;
}

QColor line_colour(const QPalette &p)
{
    return mix(p.color(QPalette::Active, QPalette::WindowText),
               p.color(QPalette::Active, QPalette::Window), 0.17);
}

static QColor accent(const QPalette &p)
{
    return p.color(QPalette::Active, QPalette::Highlight);
}

static void round_rect(QPainter *p, const QRectF &r, const QColor &fill, const QColor &edge,
                       double radius = ROUND, double width = 1)
{
    const double half = edge.isValid() ? width / 2 : 0;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(edge.isValid() ? QPen(edge, width) : QPen(Qt::NoPen));
    p->setBrush(fill.isValid() ? QBrush(fill) : QBrush(Qt::NoBrush));
    p->drawRoundedRect(r.adjusted(half, half, -half, -half), radius, radius);
    p->restore();
}

/* The text on it keeps its colour, and so do icons: a blue folder on a blue bar could not be
 * seen. */
void draw_row(QPainter *p, const QRect &r, const QPalette &pal, bool chosen, bool hover,
              bool active)
{
    if (chosen)
        round_rect(p, r, faint(accent(pal), active ? hover ? 0.42 : 0.34 : 0.2),
                   faint(accent(pal), active ? 0.7 : 0.35));
    else if (hover)
        round_rect(p, r, faint(pal.color(QPalette::Text), 0.07), {});
}

void draw_chevron(QPainter *p, const QRectF &in, int way, const QColor &c, double size)
{
    const QPointF m = in.center();
    QPolygonF line({QPointF(-size, size / 2), QPointF(0, -size / 2), QPointF(size, size / 2)});
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->translate(m);
    p->rotate(90 * way);
    p->setPen(QPen(c, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p->drawPolyline(line);
    p->restore();
}

Line::Line(Qt::Orientation o) : way(o)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    if (o == Qt::Horizontal)
        setFixedHeight(1);
    else
        setFixedWidth(1);
}

void Line::paintEvent(QPaintEvent *)
{
    QPainter(this).fillRect(rect(), line_colour(palette()));
}

/* ======================================================================== */
/* The style                                                                 */
/* ======================================================================== */

class FlatStyle : public QProxyStyle {
public:
    FlatStyle() : QProxyStyle(QStringLiteral("Fusion")) {}
    int pixelMetric(PixelMetric m, const QStyleOption *o, const QWidget *w) const override;
    int styleHint(StyleHint h, const QStyleOption *o, const QWidget *w,
                  QStyleHintReturn *r) const override;
    QSize sizeFromContents(ContentsType t, const QStyleOption *o, const QSize &s,
                           const QWidget *w) const override;
    QRect subElementRect(SubElement e, const QStyleOption *o, const QWidget *w) const override;
    QRect subControlRect(ComplexControl c, const QStyleOptionComplex *o, SubControl s,
                         const QWidget *w) const override;
    void drawPrimitive(PrimitiveElement e, const QStyleOption *o, QPainter *p,
                       const QWidget *w) const override;
    void drawControl(ControlElement e, const QStyleOption *o, QPainter *p,
                     const QWidget *w) const override;
    void drawComplexControl(ComplexControl c, const QStyleOptionComplex *o, QPainter *p,
                            const QWidget *w) const override;
    QPixmap generatedIconPixmap(QIcon::Mode mode, const QPixmap &p,
                                const QStyleOption *o) const override;
    void polish(QWidget *w) override;
    using QProxyStyle::polish;
private:
    void drawField(QPainter *p, const QStyleOption *o) const;
    void drawButton(QPainter *p, const QStyleOption *o, bool standard, bool flat) const;
    void drawBox(QPainter *p, const QStyleOption *o, bool round) const;
    void drawTab(QPainter *p, const QStyleOptionTab *o) const;
    void drawMenuItem(QPainter *p, const QStyleOptionMenuItem *o, const QWidget *w) const;
    void drawProgress(QPainter *p, const QStyleOptionProgressBar *o, bool groove) const;
    void drawScrollBar(QPainter *p, const QStyleOptionSlider *o, const QWidget *w) const;
    void drawSlider(QPainter *p, const QStyleOptionSlider *o, const QWidget *w) const;
};

/* ---- sizes ------------------------------------------------------------------------------- */

int FlatStyle::pixelMetric(PixelMetric m, const QStyleOption *o, const QWidget *w) const
{
    switch (m) {
    case PM_IndicatorWidth:
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorWidth:
    case PM_ExclusiveIndicatorHeight:
        return 18;
    case PM_CheckBoxLabelSpacing:
    case PM_RadioButtonLabelSpacing:
    case PM_LayoutHorizontalSpacing:
    case PM_LayoutVerticalSpacing:
        return 8;
    case PM_LayoutLeftMargin:
    case PM_LayoutRightMargin:
    case PM_LayoutTopMargin:
    case PM_LayoutBottomMargin:
        return 12;
    case PM_ToolBarIconSize:
        return 22;
    case PM_ToolBarItemSpacing:
        return 4;
    case PM_ToolBarFrameWidth:
    case PM_TabBarBaseHeight:
    case PM_TabBarBaseOverlap:
    case PM_TabBarTabShiftHorizontal:
    case PM_TabBarTabShiftVertical:
    case PM_ButtonShiftHorizontal:
    case PM_ButtonShiftVertical:
        return 0;
    case PM_ScrollBarExtent:
        return 13;
    case PM_ScrollBarSliderMin:
        return 36;
    case PM_SliderThickness:
    case PM_SliderControlThickness:
    case PM_SliderLength:
        return 16;
    case PM_TabBarTabHSpace:
        return 26;
    case PM_TabBarTabVSpace:
        return 16;
    case PM_TabCloseIndicatorWidth:
    case PM_TabCloseIndicatorHeight:
        return 18;
    case PM_MenuHMargin:
    case PM_MenuVMargin:
        return 4;
    case PM_SplitterWidth:
    case PM_MenuPanelWidth:
        return 1;
    case PM_DefaultFrameWidth:
        return 2;
    default:
        return QProxyStyle::pixelMetric(m, o, w);
    }
}

/* Whether one click opens a file, as KDE has it in its settings. If it is not in there, that
 * depends on the version, which Qt does not know: with two clicks, the second one would then
 * open something else. */
static bool one_click()
{
    static int known = -1;
    if (known < 0) {
        g_autofree char *path = g_build_filename(g_get_user_config_dir(), "kdeglobals", nullptr);
        g_autoptr(GKeyFile) kf = g_key_file_new();
        g_autoptr(GError) e = nullptr;
        g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, nullptr);
        known = g_key_file_get_boolean(kf, "KDE", "SingleClick", &e);
        if (e)
            known = qgetenv("KDE_SESSION_VERSION") == "5";
    }
    return known;
}

int FlatStyle::styleHint(StyleHint h, const QStyleOption *o, const QWidget *w,
                         QStyleHintReturn *r) const
{
    switch (h) {
    case SH_ItemView_ActivateItemOnSingleClick:
        return one_click();
    case SH_ComboBox_Popup:
    case SH_EtchDisabledText:
    case SH_DitherDisabledText:
    case SH_DialogButtonBox_ButtonsHaveIcons:
        return 0;
    case SH_ScrollBar_Transient:
        return 0;
    case SH_TabBar_CloseButtonPosition:
        return QTabBar::RightSide;
    default:
        return QProxyStyle::styleHint(h, o, w, r);
    }
}

QSize FlatStyle::sizeFromContents(ContentsType t, const QStyleOption *o, const QSize &s,
                                  const QWidget *w) const
{
    const int line = o ? o->fontMetrics.height() : 17, field = line + 16;
    QSize z = QProxyStyle::sizeFromContents(t, o, s, w);
    switch (t) {
    case CT_PushButton: {
        const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
        const bool text = b && !b->text.isEmpty();
        return QSize(qMax(text ? 84 : field, s.width() + (text ? 28 : 12)),
                     qMax(field, s.height() + 10));
    }
    case CT_ToolButton: {
        const auto *b = qstyleoption_cast<const QStyleOptionToolButton *>(o);
        const bool text = b && !b->text.isEmpty() && b->toolButtonStyle != Qt::ToolButtonIconOnly;
        return QSize(s.width() + (text ? 18 : 12), qMax(s.height() + 12, text ? field : 0));
    }
    case CT_LineEdit:
        return QSize(s.width() + 16, qMax(field, s.height() + 6));
    case CT_ComboBox:
        return QSize(s.width() + 46, field);
    case CT_CheckBox:
    case CT_RadioButton:
        return QSize(z.width(), qMax(z.height(), line + 7));
    case CT_MenuItem:
        if (const auto *m = qstyleoption_cast<const QStyleOptionMenuItem *>(o)) {
            if (m->menuItemType == QStyleOptionMenuItem::Separator)
                return QSize(20, 9);
            return QSize(s.width() + 74, qMax(line + 13, 30));
        }
        return z;
    case CT_MenuBarItem:
        return QSize(s.width() + 18, line + 13);
    case CT_HeaderSection:
        return QSize(z.width() + 8, line + 15);
    case CT_ItemViewItem:
        return QSize(z.width(), qMax(z.height(), line + 9));
    case CT_ProgressBar:
        if (const auto *b = qstyleoption_cast<const QStyleOptionProgressBar *>(o))
            if (!b->textVisible)
                z.setHeight(6);
        return z;
    default:
        return z;
    }
}

QRect FlatStyle::subElementRect(SubElement e, const QStyleOption *o, const QWidget *w) const
{
    const QRect r = QProxyStyle::subElementRect(e, o, w);
    const auto *frame = qstyleoption_cast<const QStyleOptionFrame *>(o);
    if (e == SE_LineEditContents && frame && frame->lineWidth > 0)
        return r.adjusted(6, 0, -6, 0);
    if (e == SE_ProgressBarGroove || e == SE_ProgressBarContents) {
        const auto *b = qstyleoption_cast<const QStyleOptionProgressBar *>(o);
        if (b && !b->textVisible)
            return o->rect;
    }
    return r;
}

/* Bars without buttons at their ends. */
static QRect scroll_part(const QStyleOptionSlider *o, QStyle::SubControl part)
{
    const bool across = o->orientation == Qt::Horizontal;
    const int length = across ? o->rect.width() : o->rect.height();
    int slider = length, at = 0;
    if (o->maximum != o->minimum) {
        const qint64 range = qint64(o->maximum) - o->minimum;
        slider = int(qint64(o->pageStep) * length / (range + o->pageStep));
        slider = qBound(qMin(36, length), slider, length);
        at = QStyle::sliderPositionFromValue(o->minimum, o->maximum, o->sliderPosition,
                                             length - slider, o->upsideDown);
    }
    const auto piece = [&](int from, int n) {
        const QRect r = across ? QRect(o->rect.x() + from, o->rect.y(), n, o->rect.height())
                               : QRect(o->rect.x(), o->rect.y() + from, o->rect.width(), n);
        return QStyle::visualRect(o->direction, o->rect, r);
    };
    switch (part) {
    case QStyle::SC_ScrollBarGroove:
        return o->rect;
    case QStyle::SC_ScrollBarSlider:
        return piece(at, slider);
    case QStyle::SC_ScrollBarSubPage:
        return piece(0, at);
    case QStyle::SC_ScrollBarAddPage:
        return piece(at + slider, length - at - slider);
    default:
        return {};
    }
}

QRect FlatStyle::subControlRect(ComplexControl c, const QStyleOptionComplex *o, SubControl s,
                                const QWidget *w) const
{
    if (c == CC_ScrollBar)
        if (const auto *bar = qstyleoption_cast<const QStyleOptionSlider *>(o))
            return scroll_part(bar, s);
    QRect r = QProxyStyle::subControlRect(c, o, s, w);
    if (c == CC_ComboBox && (s == SC_ComboBoxEditField || s == SC_ComboBoxArrow)) {
        const QRect in = o->rect.adjusted(s == SC_ComboBoxArrow ? o->rect.width() - 30 : 9, 2,
                                          s == SC_ComboBoxArrow ? 0 : -30, -2);
        r = visualRect(o->direction, o->rect, in);
    }
    return r;
}

/* ---- parts --------------------------------------------------------------------------------- */

static bool enabled(const QStyleOption *o)
{
    return o->state & QStyle::State_Enabled;
}

static bool under_pointer(const QStyleOption *o)
{
    return enabled(o) && o->state & QStyle::State_MouseOver;
}

/* Has the keyboard, and that is of interest: not after a click. */
static bool by_keys(const QStyleOption *o)
{
    return o->state & QStyle::State_HasFocus && o->state & QStyle::State_KeyboardFocusChange;
}

void FlatStyle::drawField(QPainter *p, const QStyleOption *o) const
{
    const QPalette &c = o->palette;
    const bool focus = o->state & State_HasFocus && enabled(o);
    const QColor base = c.color(QPalette::Base), text = c.color(QPalette::Active, QPalette::Text);
    const QColor edge = focus ? accent(c) : mix(text, base, under_pointer(o) ? 0.45 : 0.28);
    round_rect(p, o->rect, enabled(o) ? base : mix(base, c.color(QPalette::Window), 0.4), edge,
               ROUND, focus ? 2 : 1);
}

void FlatStyle::drawButton(QPainter *p, const QStyleOption *o, bool standard, bool flat) const
{
    const QPalette &c = o->palette;
    const QColor text = c.color(QPalette::Active, QPalette::ButtonText);
    const QColor ground = c.color(QPalette::Window);
    const bool down = o->state & State_Sunken, on = o->state & State_On;
    const bool hover = under_pointer(o);
    QColor fill, edge;
    if (standard && enabled(o)) {
        fill = mix(accent(c), down ? Qt::black : Qt::white, down ? 0.85 : hover ? 0.9 : 1);
    } else if (flat) {
        fill = on     ? faint(accent(c), hover ? 0.4 : 0.3)
               : down ? faint(text, 0.17) : hover ? faint(text, 0.1) : QColor();
    } else {
        fill = on ? mix(accent(c), ground, 0.3)
                  : mix(text, ground, down ? 0.2 : hover ? 0.15 : enabled(o) ? 0.09 : 0.04);
        edge = mix(text, ground, enabled(o) ? 0.27 : 0.14);
    }
    round_rect(p, o->rect, fill, edge);
    if (by_keys(o))
        round_rect(p, QRectF(o->rect).adjusted(2, 2, -2, -2), {},
                   standard ? c.color(QPalette::HighlightedText) : accent(c), ROUND - 2, 1.5);
}

void FlatStyle::drawBox(QPainter *p, const QStyleOption *o, bool round) const
{
    const QPalette &c = o->palette;
    const int side = qMin(o->rect.width(), o->rect.height());
    const QRectF r = alignedRect(o->direction, Qt::AlignCenter, QSize(side, side), o->rect);
    const bool on = o->state & (State_On | State_NoChange);
    const QColor base = c.color(QPalette::Base), text = c.color(QPalette::Active, QPalette::Text);
    const QColor full = enabled(o) ? accent(c) : mix(text, base, 0.4);
    const QColor edge = on ? full : under_pointer(o) || by_keys(o) ? accent(c)
                                  : mix(text, base, enabled(o) ? 0.55 : 0.25);
    const double radius = round ? side / 2.0 : 4;
    round_rect(p, r, on ? full : base, edge, radius, by_keys(o) && !on ? 2 : 1.3);
    if (by_keys(o) && on)
        round_rect(p, r.adjusted(-2, -2, 2, 2), {}, faint(accent(c), 0.6), radius + 2, 1.5);
    if (!on)
        return;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->translate(r.topLeft());
    p->scale(side / 18.0, side / 18.0);
    const QColor sign = c.color(QPalette::Active, QPalette::HighlightedText);
    if (round) {
        p->setPen(Qt::NoPen);
        p->setBrush(sign);
        p->drawEllipse(QPointF(9, 9), 3.2, 3.2);
    } else {
        p->setPen(QPen(sign, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        if (o->state & State_NoChange)
            p->drawLine(QPointF(5.5, 9), QPointF(12.5, 9));
        else
            p->drawPolyline(QPolygonF({QPointF(5, 9.4), QPointF(7.9, 12.2), QPointF(13, 6.2)}));
    }
    p->restore();
}

void FlatStyle::drawPrimitive(PrimitiveElement e, const QStyleOption *o, QPainter *p,
                              const QWidget *w) const
{
    const QPalette &c = o->palette;
    const auto *frame = qstyleoption_cast<const QStyleOptionFrame *>(o);
    switch (e) {
    case PE_PanelLineEdit:
    case PE_FrameLineEdit:
        if (!frame || frame->lineWidth > 0)
            drawField(p, o);
        return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorRadioButton:
        drawBox(p, o, e == PE_IndicatorRadioButton);
        return;
    case PE_IndicatorItemViewItemCheck:
        drawBox(p, o, false);
        return;
    case PE_PanelButtonCommand: {
        const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
        const bool standard = b && b->features & QStyleOptionButton::DefaultButton;
        drawButton(p, o, standard, b && b->features & QStyleOptionButton::Flat);
        return;
    }
    case PE_PanelButtonTool:
        drawButton(p, o, false, o->state & State_AutoRaise);
        return;
    case PE_FrameDefaultButton:
    case PE_PanelItemViewRow:
    case PE_PanelStatusBar:
    case PE_FrameStatusBarItem:
        return;
    case PE_FrameFocusRect:
        if (o->state & State_KeyboardFocusChange)
            round_rect(p, o->rect, {}, faint(accent(c), 0.9), ROUND - 2, 1.5);
        return;
    case PE_PanelItemViewItem: {
        const auto *i = qstyleoption_cast<const QStyleOptionViewItem *>(o);
        if (i && i->backgroundBrush.style() != Qt::NoBrush)
            p->fillRect(o->rect, i->backgroundBrush);
        draw_row(p, o->rect, c, o->state & State_Selected, under_pointer(o),
                 o->state & State_Active);
        return;
    }
    case PE_Frame:
    case PE_FrameGroupBox:
        round_rect(p, o->rect, {}, mix(c.color(QPalette::WindowText), c.color(QPalette::Window),
                                       0.25), 4);
        return;
    case PE_PanelMenu:
    case PE_FrameMenu:
        if (e == PE_PanelMenu) {
            const bool see_through = w && w->testAttribute(Qt::WA_TranslucentBackground);
            const QColor ground = mix(c.color(QPalette::Text), c.color(QPalette::Window), 0.03);
            if (!see_through)
                p->fillRect(o->rect, ground);
            round_rect(p, o->rect, ground, mix(c.color(QPalette::WindowText), ground, 0.25),
                       see_through ? ROUND + 1 : 0);
        }
        return;
    case PE_PanelTipLabel:
        p->fillRect(o->rect, c.color(QPalette::ToolTipBase));
        p->setPen(mix(c.color(QPalette::ToolTipText), c.color(QPalette::ToolTipBase), 0.3));
        p->drawRect(o->rect.adjusted(0, 0, -1, -1));
        return;
    case PE_FrameTabWidget:
        return;
    case PE_FrameTabBarBase:        /* but the tab in front is one with what is below */
        if (const auto *b = qstyleoption_cast<const QStyleOptionTabBarBase *>(o)) {
            const QRect line(o->rect.x(), o->rect.bottom(), o->rect.width(), 1);
            const QRect front = b->selectedTabRect;
            p->fillRect(QRect(line.topLeft(), QPoint(front.left() - 1, line.bottom())),
                        line_colour(c));
            p->fillRect(QRect(QPoint(front.right() + 1, line.top()), line.bottomRight()),
                        line_colour(c));
        }
        return;
    case PE_IndicatorTabClose: {
        const bool over = under_pointer(o);
        const QColor text = c.color(QPalette::WindowText);
        if (over)
            round_rect(p, o->rect, faint(text, o->state & State_Sunken ? 0.3 : 0.17), {}, 9);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(faint(text, over ? 1 : 0.7), 1.4, Qt::SolidLine, Qt::RoundCap));
        const QPointF m = QRectF(o->rect).center();
        p->drawLine(m + QPointF(-3.2, -3.2), m + QPointF(3.2, 3.2));
        p->drawLine(m + QPointF(-3.2, 3.2), m + QPointF(3.2, -3.2));
        p->restore();
        return;
    }
    case PE_IndicatorArrowUp:
    case PE_IndicatorArrowRight:
    case PE_IndicatorArrowDown:
    case PE_IndicatorArrowLeft:
        draw_chevron(p, o->rect,
                e == PE_IndicatorArrowUp ? 0 : e == PE_IndicatorArrowRight ? 1
                : e == PE_IndicatorArrowDown ? 2 : 3,
                faint(c.color(QPalette::WindowText), enabled(o) ? 0.75 : 0.35),
                qMin(4.0, o->rect.width() / 3.0));
        return;
    case PE_IndicatorHeaderArrow:
        if (const auto *h = qstyleoption_cast<const QStyleOptionHeader *>(o))
            if (h->sortIndicator != QStyleOptionHeader::None)
                draw_chevron(p, o->rect, h->sortIndicator == QStyleOptionHeader::SortUp ? 2 : 0,
                        faint(c.color(QPalette::WindowText), 0.75), 3.5);
        return;
    case PE_IndicatorBranch:
        if (o->state & State_Children)
            draw_chevron(p, o->rect, o->state & State_Open ? 2 : o->direction == Qt::RightToLeft ? 3 : 1,
                    faint(c.color(QPalette::WindowText), 0.75), 3.5);
        return;
    case PE_IndicatorToolBarSeparator:
        p->fillRect(QRect(o->rect.center().x(), o->rect.y() + 7, 1, o->rect.height() - 14),
                    line_colour(c));
        return;
    default:
        QProxyStyle::drawPrimitive(e, o, p, w);
    }
}

/* ---- controls ------------------------------------------------------------------------------- */

/* The one in front has the colour of what it shows, and belongs to it. */
void FlatStyle::drawTab(QPainter *p, const QStyleOptionTab *o) const
{
    const QPalette &c = o->palette;
    const QRect r = o->rect;
    if (o->state & State_Selected) {
        p->fillRect(r, c.color(QPalette::Base));
        p->fillRect(QRect(r.x(), r.y(), r.width(), 3), accent(c));
        p->fillRect(QRect(r.right(), r.y(), 1, r.height()), line_colour(c));
        if (o->position != QStyleOptionTab::Beginning && o->position != QStyleOptionTab::OnlyOneTab)
            p->fillRect(QRect(r.left() - 1, r.y(), 1, r.height()), line_colour(c));
        return;
    }
    if (under_pointer(o))
        p->fillRect(r, faint(c.color(QPalette::WindowText), 0.06));
    p->fillRect(QRect(r.right(), r.y() + 9, 1, r.height() - 18), line_colour(c));
}

void FlatStyle::drawMenuItem(QPainter *p, const QStyleOptionMenuItem *o, const QWidget *w) const
{
    const QPalette &c = o->palette;
    const auto place = [o](int from_left, int width) {
        return visualRect(o->direction, o->rect, QRect(o->rect.x() + from_left, o->rect.y(),
                                                       width, o->rect.height()));
    };
    if (o->menuItemType == QStyleOptionMenuItem::Separator) {
        p->fillRect(QRect(o->rect.x() + 8, o->rect.center().y(), o->rect.width() - 16, 1),
                    line_colour(c));
        return;
    }
    const bool on = o->state & State_Selected && enabled(o);
    if (on)
        draw_row(p, o->rect, c, true, false, true);
    const QRect sign = place(8, 20);
    if (o->checkType != QStyleOptionMenuItem::NotCheckable) {
        QStyleOption box = *o;
        box.rect = alignedRect(o->direction, Qt::AlignCenter, QSize(16, 16), sign);
        box.state = (o->state & State_Enabled) | (o->checked ? State_On : State_Off);
        drawBox(p, &box, o->checkType == QStyleOptionMenuItem::Exclusive);
    } else if (!o->icon.isNull()) {
        o->icon.paint(p, alignedRect(o->direction, Qt::AlignCenter, QSize(16, 16), sign),
                      Qt::AlignCenter, enabled(o) ? QIcon::Normal : QIcon::Disabled);
    }
    const QColor text = c.color(enabled(o) ? QPalette::Active : QPalette::Disabled,
                                QPalette::WindowText);
    const QStringList parts = o->text.split('\t');
    const int lead = Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextShowMnemonic;
    const bool keys = styleHint(SH_UnderlineShortcut, o, w, nullptr);
    p->save();
    p->setPen(text);
    p->setFont(o->font);
    p->drawText(place(38, o->rect.width() - 64),
                int(visualAlignment(o->direction, Qt::AlignLeft)) | lead |
                    (keys ? 0 : Qt::TextHideMnemonic), parts[0]);
    if (parts.size() > 1) {
        p->setPen(faint(text, 0.6));
        p->drawText(place(38, o->rect.width() - 38 - 12),
                    int(visualAlignment(o->direction, Qt::AlignRight)) | lead, parts[1]);
    }
    p->restore();
    if (o->menuItemType == QStyleOptionMenuItem::SubMenu)
        draw_chevron(p, place(o->rect.width() - 24, 16), o->direction == Qt::RightToLeft ? 3 : 1,
                faint(text, 0.75));
}

void FlatStyle::drawProgress(QPainter *p, const QStyleOptionProgressBar *o, bool groove) const
{
    const QPalette &c = o->palette;
    QRectF r = o->rect;
    const double high = qMin(6.0, r.height());
    r = QRectF(r.x(), r.center().y() - high / 2, r.width(), high);
    if (groove) {
        round_rect(p, r, faint(c.color(QPalette::WindowText), 0.16), {}, high / 2);
        return;
    }
    double from = 0, part = 0;
    if (o->maximum > o->minimum) {
        part = double(o->progress - o->minimum) / (o->maximum - o->minimum);
    } else {                        /* it is not known how long: something runs to and fro */
        const double t = (QTime::currentTime().msecsSinceStartOfDay() % 2400) / 1200.0;
        part = 0.25;
        from = (t < 1 ? t : 2 - t) * (1 - part);
    }
    if (part <= 0)
        return;
    QRectF done(r.x() + from * r.width(), r.y(), qMax(high, part * r.width()), high);
    if (o->direction == Qt::RightToLeft)
        done.moveLeft(r.right() - (done.right() - r.x()));
    round_rect(p, done, accent(c), {}, high / 2);
}

void FlatStyle::drawControl(ControlElement e, const QStyleOption *o, QPainter *p,
                            const QWidget *w) const
{
    const QPalette &c = o->palette;
    switch (e) {
    case CE_PushButtonBevel:
        if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o)) {
            drawPrimitive(PE_PanelButtonCommand, o, p, w);
            if (b->features & QStyleOptionButton::HasMenu)
                draw_chevron(p, visualRect(o->direction, o->rect,
                                      o->rect.adjusted(o->rect.width() - 22, 0, -6, 0)), 2,
                        c.color(QPalette::ButtonText));
        }
        return;
    case CE_PushButtonLabel:
        if (const auto *b = qstyleoption_cast<const QStyleOptionButton *>(o);
            b && b->features & QStyleOptionButton::DefaultButton && enabled(o)) {
            QStyleOptionButton with = *b;
            with.palette.setColor(QPalette::ButtonText,
                                  c.color(QPalette::Active, QPalette::HighlightedText));
            QProxyStyle::drawControl(e, &with, p, w);
            return;
        }
        break;
    case CE_TabBarTabShape:
        if (const auto *t = qstyleoption_cast<const QStyleOptionTab *>(o))
            drawTab(p, t);
        return;
    case CE_MenuItem:
        if (const auto *m = qstyleoption_cast<const QStyleOptionMenuItem *>(o))
            drawMenuItem(p, m, w);
        return;
    case CE_MenuEmptyArea:
    case CE_ToolBar:
    case CE_MenuBarEmptyArea:
        return;
    case CE_MenuBarItem:
        if (const auto *m = qstyleoption_cast<const QStyleOptionMenuItem *>(o)) {
            if (o->state & (State_Selected | State_Sunken))
                draw_row(p, o->rect.adjusted(1, 2, -1, -2), c, true, false, true);
            drawItemText(p, o->rect, Qt::AlignCenter | Qt::TextShowMnemonic | Qt::TextSingleLine,
                         c, enabled(o), m->text, QPalette::WindowText);
        }
        return;
    case CE_ProgressBarGroove:
    case CE_ProgressBarContents:
        if (const auto *b = qstyleoption_cast<const QStyleOptionProgressBar *>(o))
            drawProgress(p, b, e == CE_ProgressBarGroove);
        return;
    case CE_HeaderSection:
        p->fillRect(o->rect, c.color(QPalette::Base));
        if (under_pointer(o))
            p->fillRect(o->rect, faint(c.color(QPalette::WindowText), 0.06));
        p->fillRect(QRect(o->rect.x(), o->rect.bottom(), o->rect.width(), 1), line_colour(c));
        return;
    case CE_HeaderEmptyArea:
        p->fillRect(o->rect, c.color(QPalette::Base));
        p->fillRect(QRect(o->rect.x(), o->rect.bottom(), o->rect.width(), 1), line_colour(c));
        return;
    case CE_Splitter:
        p->fillRect(o->rect, line_colour(c));
        return;
    case CE_RubberBand:
        round_rect(p, o->rect, faint(accent(c), 0.2), faint(accent(c), 0.8), 3);
        return;
    case CE_ItemViewItem:
        if (const auto *i = qstyleoption_cast<const QStyleOptionViewItem *>(o)) {
            QStyleOptionViewItem with = *i;     /* see draw_row() */
            for (auto g : {QPalette::Active, QPalette::Inactive})
                with.palette.setColor(g, QPalette::HighlightedText, c.color(g, QPalette::Text));
            QProxyStyle::drawControl(e, &with, p, w);
            return;
        }
        break;
    default:
        break;
    }
    QProxyStyle::drawControl(e, o, p, w);
}

void FlatStyle::drawScrollBar(QPainter *p, const QStyleOptionSlider *o, const QWidget *w) const
{
    const QPalette &c = o->palette;
    const bool across = o->orientation == Qt::Horizontal;
    const bool over = under_pointer(o), held = o->state & State_Sunken &&
                                               o->activeSubControls & SC_ScrollBarSlider;
    if (o->maximum == o->minimum)
        return;
    const double thick = over || held ? 7 : 5;
    QRectF r = subControlRect(CC_ScrollBar, o, SC_ScrollBarSlider, w);
    r = across ? QRectF(r.x() + 3, r.center().y() - thick / 2, r.width() - 6, thick)
               : QRectF(r.center().x() - thick / 2, r.y() + 3, thick, r.height() - 6);
    round_rect(p, r, held ? accent(c) : faint(c.color(QPalette::Text), over ? 0.5 : 0.3), {},
               thick / 2);
}

void FlatStyle::drawSlider(QPainter *p, const QStyleOptionSlider *o, const QWidget *w) const
{
    const QPalette &c = o->palette;
    const bool across = o->orientation == Qt::Horizontal;
    const QRectF all = o->rect, handle = subControlRect(CC_Slider, o, SC_SliderHandle, w);
    const QPointF m = handle.center();
    const QColor full = enabled(o) ? accent(c) : mix(c.color(QPalette::WindowText),
                                                     c.color(QPalette::Window), 0.4);
    QRectF line = across ? QRectF(all.x() + 2, m.y() - 2, all.width() - 4, 4)
                         : QRectF(m.x() - 2, all.y() + 2, 4, all.height() - 4);
    round_rect(p, line, faint(c.color(QPalette::WindowText), 0.2), {}, 2);
    /* The part up to the handle, from the end where the least is. */
    const bool from_left = o->upsideDown ? !across : across;
    if (across && !o->upsideDown)
        line.setRight(m.x());
    else if (across)
        line.setLeft(m.x());
    else if (from_left)
        line.setTop(m.y());
    else
        line.setBottom(m.y());
    round_rect(p, line, full, {}, 2);
    const double r = under_pointer(o) || o->state & State_Sunken ? 8 : 7;
    round_rect(p, QRectF(m.x() - r, m.y() - r, 2 * r, 2 * r), full,
               by_keys(o) ? c.color(QPalette::WindowText) : QColor(), r, 1.5);
}

void FlatStyle::drawComplexControl(ComplexControl control, const QStyleOptionComplex *o,
                                   QPainter *p, const QWidget *w) const
{
    if (control == CC_ScrollBar) {
        if (const auto *s = qstyleoption_cast<const QStyleOptionSlider *>(o))
            drawScrollBar(p, s, w);
        return;
    }
    if (control == CC_Slider) {
        if (const auto *s = qstyleoption_cast<const QStyleOptionSlider *>(o))
            drawSlider(p, s, w);
        return;
    }
    if (const auto *b = qstyleoption_cast<const QStyleOptionComboBox *>(o);
        control == CC_ComboBox && b) {
        if (b->editable)
            drawField(p, o);
        else
            drawButton(p, o, false, !b->frame);
        draw_chevron(p, subControlRect(control, o, SC_ComboBoxArrow, w), 2,
                faint(o->palette.color(QPalette::ButtonText), enabled(o) ? 0.8 : 0.35));
        return;
    }
    if (const auto *b = qstyleoption_cast<const QStyleOptionToolButton *>(o);
        control == CC_ToolButton && b) {
        QStyleOptionToolButton with = *b;
        const bool menu = b->features & QStyleOptionToolButton::HasMenu &&
                          !b->text.isEmpty() && b->toolButtonStyle != Qt::ToolButtonIconOnly;
        drawPrimitive(PE_PanelButtonTool, o, p, w);
        if (menu) {
            const QRect at = o->rect.adjusted(o->rect.width() - 20, 0, -6, 0);
            draw_chevron(p, visualRect(o->direction, o->rect, at), 2,
                    faint(o->palette.color(QPalette::ButtonText), enabled(o) ? 0.8 : 0.35), 3.5);
            with.rect = visualRect(o->direction, o->rect, o->rect.adjusted(0, 0, -14, 0));
        }
        drawControl(CE_ToolButtonLabel, &with, p, w);
        return;
    }
    QProxyStyle::drawComplexControl(control, o, p, w);
}

/* What cannot be used now is paler, whatever its colours are. */
QPixmap FlatStyle::generatedIconPixmap(QIcon::Mode mode, const QPixmap &p,
                                       const QStyleOption *o) const
{
    if (mode == QIcon::Normal || mode == QIcon::Active || mode == QIcon::Selected)
        return p;
    QPixmap pale(p.size());
    pale.setDevicePixelRatio(p.devicePixelRatio());
    pale.fill(Qt::transparent);
    QPainter to(&pale);
    to.setOpacity(0.35);
    to.drawPixmap(0, 0, p);
    return pale;
}

void FlatStyle::polish(QWidget *w)
{
    QProxyStyle::polish(w);
    if (qobject_cast<QAbstractButton *>(w) || qobject_cast<QComboBox *>(w) ||
        qobject_cast<QAbstractSlider *>(w) || qobject_cast<QLineEdit *>(w) ||
        qobject_cast<QTabBar *>(w) || qobject_cast<QHeaderView *>(w))
        w->setAttribute(Qt::WA_Hover);
    /* On X11 it is not known whether anything can be seen through at all. */
    if (qobject_cast<QMenu *>(w) && QGuiApplication::platformName().startsWith("wayland"))
        w->setAttribute(Qt::WA_TranslucentBackground);
}

/* ======================================================================== */
/* Choosing it                                                               */
/* ======================================================================== */

/* How much two colours differ, from 1 to 21, as the accessibility guidelines count it. */
static double contrast(const QColor &a, const QColor &b)
{
    const auto light = [](const QColor &c) {
        const auto part = [](double v) {
            return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * part(c.redF()) + 0.7152 * part(c.greenF()) + 0.0722 * part(c.blueF());
    };
    const double x = light(a) + 0.05, y = light(b) + 0.05;
    return x > y ? x / y : y / x;
}

/* Some versions of Qt take the colours of KDE but not that of example texts, which then is
 * black in dark colours, too. */
static void mend_colours()
{
    static bool busy;
    if (busy)
        return;
    const QPalette now = QGuiApplication::palette();
    const QColor base = now.color(QPalette::Base), text = now.color(QPalette::Text);
    QColor hint = now.color(QPalette::PlaceholderText);
    hint = mix(QColor(hint.rgb()), base, hint.alphaF());
    if (contrast(hint, base) > 2.6 || contrast(text, base) < 3)
        return;
    busy = true;
    QPalette p;                     /* only this one, so that all others follow the desktop */
    p.setColor(QPalette::PlaceholderText, mix(text, base, 0.55));
    QApplication::setPalette(p);
    busy = false;
}

class ColourWatch : public QObject {
protected:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        if (o == qApp && e->type() == QEvent::ApplicationPaletteChange)
            mend_colours();
        return false;
    }
};

void style_init()
{
    static ColourWatch watch;
    if (QApplication::style()->name().compare("fusion", Qt::CaseInsensitive) == 0)
        QApplication::setStyle(new FlatStyle);
    qApp->installEventFilter(&watch);
    mend_colours();
}
