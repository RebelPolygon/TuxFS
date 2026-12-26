/* TuxFS - questions, messages, and dialogs for files.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * None of them is waited for: vaults can get locked and programs can end while one is
 * open. */
#include "ui.h"

static QList<Dialog *> open_ones;

/* The window can be hidden while a mounted vault needs attention. */
QWidget *parent_window()
{
    return win && win->isVisible() ? win : nullptr;
}

/* What buttons look like where the desktop wants them to have icons. */
static QIcon button_icon(const QString &label)
{
    static const char *const known[][2] = {
        {"Cancel", "dialog-cancel"}, {"OK", "dialog-ok"}, {"Close", "dialog-close"},
        {"Delete", "edit-delete"}, {"Wipe", "edit-delete"}, {"Discard", "edit-delete"},
        {"Save", "document-save"}, {"Rename", "edit-rename"}, {"Lock", "object-locked"}};
    if (qApp->style()->styleHint(QStyle::SH_DialogButtonBox_ButtonsHaveIcons))
        for (const auto &k : known)
            if (label.startsWith(k[0]))
                return QIcon::fromTheme(k[1]);
    return {};
}

Dialog::Dialog(const QString &title, const QString &body, const QStringList &labels,
               Answer func, Style how)
    : QDialog(parent_window()), row(new QHBoxLayout), texts(new QVBoxLayout),
      outer(new QVBoxLayout(this)), content(new QWidget), scroll(new QScrollArea),
      answer(std::move(func))
{
    /* The title of a window can be read by other programs, so it must not name files. */
    setWindowTitle("TuxFS");
    setAccessibleName(title);
    setAttribute(Qt::WA_DeleteOnClose);
    auto *inner = new QHBoxLayout(content);
    const QIcon known = how == NoIcon ? QIcon()
                        : QIcon::fromTheme(how == Destructive  ? "dialog-warning"
                                           : labels.size() > 1 ? "dialog-question"
                                                               : "dialog-information");
    inner->setContentsMargins(0, 0, 0, 0);
    inner->setSpacing(16);
    inner->addLayout(texts, 1);
    if (!known.isNull() || how == Destructive)
        addPicture(known.isNull() ? icon("warning") : known,
                   style()->pixelMetric(QStyle::PM_MessageBoxIconSize, nullptr, this));
    texts->setSpacing(12);
    texts->addWidget(heading(title, 1.25));
    if (!body.isEmpty())
        texts->addWidget(text_label(body));
    texts->addStretch();
    content->installEventFilter(this);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setWidget(content);
    outer->setContentsMargins(24, 22, 24, 20);
    outer->setSpacing(12);
    outer->addWidget(scroll);
    outer->addSpacing(8);
    outer->addLayout(row);
    row->setSpacing(10);
    outer->setSizeConstraint(QLayout::SetFixedSize);
    row->addStretch();
    for (int i = 0; i < labels.size(); i++) {
        auto *b = new QPushButton(button_icon(labels[i]), labels[i]);
        connect(b, &QPushButton::clicked, this, [this, i] { pressed(i); });
        row->addWidget(b);
        buttons << b;
    }
    setStandard(how == Destructive ? 0 : labels.size() - 1);
    open_ones << this;
}

void Dialog::setStandard(int i)
{
    buttons[i]->setDefault(true);
    buttons[i]->setFocus();
}

void Dialog::addPicture(const QIcon &sign, int side)
{
    auto *shown = new QLabel;
    auto *inner = static_cast<QHBoxLayout *>(content->layout());
    shown->setPixmap(large_icon(sign, side, devicePixelRatioF()));
    inner->insertWidget(0, shown, 0, Qt::AlignTop);
}

void Dialog::add(QWidget *w)
{
    wide = true;
    texts->insertWidget(texts->count() - 1, w);
}

void Dialog::pressed(int button)
{
    const Answer func = std::exchange(answer, nullptr);
    done(Accepted);
    if (func)
        func(button);
}

/* Any other way to close it. */
void Dialog::done(int result)
{
    const Answer func = std::exchange(answer, nullptr);
    open_ones.removeOne(this);
    QDialog::done(result);
    if (func)
        func(-1);
}

void Dialog::dismiss(const void *owner)
{
    for (Dialog *d : QList(open_ones))
        if (open_ones.contains(d) && d->owner == owner)
            d->reject();
}

/* As wide as is good to read, and as high as that makes it. On a small screen the contents
 * scroll, while the buttons stay in sight. */
void Dialog::fit()
{
    const int one = fontMetrics().averageCharWidth();
    const int most = screen()->availableSize().height() - 160;
    int w = letters * one;
    if (!wide) {
        int text = 0;
        for (const QLabel *l : content->findChildren<QLabel *>())
            for (const QString &line : l->text().split('\n'))
                text = qMax(text, l->fontMetrics().horizontalAdvance(line));
        w = qBound(34 * one, text + 64, 62 * one);
    }
    const QLayout *l = content->layout();
    const int h = l->hasHeightForWidth() ? l->totalHeightForWidth(w) : l->sizeHint().height();
    if (h > most)
        w += style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, this);
    /* Not by itself: with the bar, lines can need so much more space that it stays. */
    scroll->setVerticalScrollBarPolicy(h > most ? Qt::ScrollBarAsNeeded
                                                : Qt::ScrollBarAlwaysOff);
    const QSize size(w, qMin(h, most));
    if (scroll->size() != size || scroll->minimumSize() != size)
        scroll->setFixedSize(size);
}

/* The size has to be final before the window appears: one that changes at that moment can end
 * up in a corner of the screen. */
void Dialog::showEvent(QShowEvent *e)
{
    fit();
    outer->activate();
    QDialog::showEvent(e);
}

bool Dialog::eventFilter(QObject *o, QEvent *e)
{
    if (e->type() == QEvent::LayoutRequest)
        fit();
    return QDialog::eventFilter(o, e);
}

void ask(const void *owner, const QString &title, const QString &body,
         const QStringList &labels, Dialog::Style style, Dialog::Answer answer)
{
    auto *d = new Dialog(title, body, labels, std::move(answer), style);
    d->belongTo(owner);
    d->open();
}

void ask_name(const void *owner, const QString &title, const QString &initial, int select,
              const QString &ok, std::function<void(const QString &)> func)
{
    auto *field = new QLineEdit(initial);
    auto *d = new Dialog(title, {}, {"Cancel", ok}, [field, func](int response) {
        if (response == 1 && !field->text().isEmpty())
            func(field->text());
    });
    field->setAccessibleName(title);
    d->belongTo(owner);
    d->add(field);
    field->setFocus();
    field->setSelection(0, select < 0 ? int(initial.size()) : select);
    d->open();
}

/* ---- questions of the shared part ------------------------------------------------------ */

gpointer front_ask(const Question *q, AnswerFunc func, gpointer data)
{
    QStringList labels;
    QCheckBox *box[2] = {};
    for (int i = 0; i < 5 && q->labels[i]; i++)
        labels << q->labels[i];
    for (int i = 0; i < 2 && q->checks[i]; i++) {
        box[i] = new QCheckBox(q->checks[i]);
        box[i]->setChecked(q->checked >> i & 1);
    }
    const auto answer = [=](int response) {
        unsigned checked = 0;
        for (int i = 0; i < 2; i++)
            checked |= box[i] && box[i]->isChecked() ? 1u << i : 0;
        if (func)
            func(response, checked, data);
    };
    auto *d = new Dialog(q->title, q->body, labels, answer,
                         q->destructive ? Dialog::Destructive : Dialog::Plain);
    for (QCheckBox *b : box)
        if (b)
            d->add(b);
    if (q->lines) {
        auto *text = new SecretText(q->about);
        text->setPlainText(q->lines);
        text->setReadOnly(true);
        text->setAccessibleName(q->lines_title ? q->lines_title : q->title);
        text->setTabChangesFocus(true);
        text->setFixedHeight(text->fontMetrics().height() * (q->lines_title ? 9 : 13));
        d->add(q->lines_title ? new Expander(q->lines_title, text) : (QWidget *)text);
    }
    if (q->standard)
        d->setStandard(q->standard);
    d->belongTo(q->about);
    d->open();
    return d;
}

void front_withdraw(gpointer question)
{
    ((Dialog *)question)->reject();
}

bool front_has_dialogs(void)
{
    /* Others do not hold up the window. */
    for (const QWidget *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->isModal() && dynamic_cast<const QDialog *>(w))
            return true;
    return choosing();
}
