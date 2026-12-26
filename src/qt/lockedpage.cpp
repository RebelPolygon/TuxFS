/* TuxFS - the page of a locked vault, and the one that greets.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

/* A column in the middle of a page, which scrolls if there is little space. */
static QVBoxLayout *middle_of(QWidget *page, int letters)
{
    auto *all = new QVBoxLayout(page);
    auto *scroll = new QScrollArea;
    auto *inner = new QWidget, *box = new QWidget;
    auto *grid = new QGridLayout(inner);
    auto *column = new QVBoxLayout(box);
    box->setMaximumWidth(letters * page->fontMetrics().averageCharWidth());
    box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    grid->setRowStretch(0, 2);
    grid->addWidget(box, 1, 0);
    grid->setRowStretch(2, 3);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(8);
    grid->setContentsMargins(24, 24, 24, 24);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(inner);
    scroll->setFocusPolicy(Qt::NoFocus);
    all->setContentsMargins(0, 0, 0, 0);
    all->addWidget(scroll);
    return column;
}

static QLabel *centered(QLabel *l)
{
    l->setAlignment(Qt::AlignCenter);
    return l;
}

/* Text in the middle whose lines are about equally long, so that no single word ends up below
 * the others. */
class Paragraph : public QLabel {
public:
    explicit Paragraph(const QString &text) : QLabel(text) { setWordWrap(true); }
protected:
    void paintEvent(QPaintEvent *) override
    {
        const int how = int(Qt::AlignHCenter) | int(Qt::TextWordWrap);
        const auto high = [this, how](int w) {
            return fontMetrics().boundingRect(QRect(0, 0, w, 10000), how, text()).height();
        };
        const int needed = high(width());
        int few = width() / 2, many = width();
        while (many - few > 4) {
            const int half = (few + many) / 2;
            (high(half) == needed ? many : few) = half;
        }
        QPainter(this).drawText(QRect((width() - many) / 2, 0, many, height()), how, text());
    }
};

/* The folder icons of some themes can hardly be seen in the dark. */
class Emblem : public QWidget {
public:
    Emblem() { setFixedSize(96, 96); }
protected:
    void paintEvent(QPaintEvent *) override
    {
        const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
        const QColor text = palette().color(QPalette::Active, QPalette::WindowText);
        const int side = 44;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(mix(accent, palette().color(QPalette::Window), 0.24));
        p.drawEllipse(rect());
        p.drawPixmap(QRect((width() - side) / 2, (height() - side) / 2 - 1, side, side),
                     glyph("lock", qRound(side * devicePixelRatioF()), mix(text, accent, 0.72)));
    }
};

/* A page without files. Vaults can be dropped on it. */
class PlainPage : public Page {
public:
    PlainPage(Kind k, TfVault *v) : Page(k, v, "") { setAcceptDrops(true); }
protected:
    void dragEnterEvent(QDragEnterEvent *e) override
    {
        if (!e->mimeData()->hasUrls() || parcel_in(e->mimeData()))
            return;
        e->setDropAction(Qt::CopyAction);
        e->accept();
    }
    void dropEvent(QDropEvent *e) override
    {
        GSList *files = files_in(e->mimeData());
        files_dropped_outside(tv, files);
        g_slist_free_full(files, g_object_unref);
        e->setDropAction(Qt::CopyAction);
        e->accept();
    }
};

/* ======================================================================== */
/* A locked vault                                                            */
/* ======================================================================== */

class LockedPage : public PlainPage {
public:
    explicit LockedPage(TfVault *tv);
    void takeFocus() override;
    void retry(VaultOpenFlags more) override;
    void settingsChanged() override { showState(); }
private:
    void unlock(bool with_key);
    void ended(const GError *error);
    void showState();
    void showStep();
    QLabel      *name, *about, *place;
    MessageBar  *missing, *problem;
    QPushButton *use_key, *button;
    LinkButton  *reset;
    PasswordEdit *password;
    QCheckBox   *save;
    Spinner     *spinner;
    QTimer       step;                          /* while there is progress to show */
    VaultOpenFlags flags = VaultOpenFlags(0);
};

LockedPage::LockedPage(TfVault *v)
    : PlainPage(Locked, v), name(centered(heading({}, 1.7))), about(centered(text_label({}, true))),
      place(centered(small_label())),
      missing(new MessageBar(MessageBar::Warning,
                             v->packed
                                 ? "The vault's file is not there. Is a drive not connected, "
                                   "or was it moved?"
                                 : "The vault's folder is not there. Is a drive not "
                                   "connected, or was it moved?")),
      problem(new MessageBar(MessageBar::Bad, {})),
      use_key(new QPushButton(::icon("key"), "Unlock with the saved key")),
      button(new QPushButton("Unlock")), reset(new LinkButton("Forgot the password?")),
      password(new PasswordEdit), save(new QCheckBox("Save the key in the keyring")),
      spinner(new Spinner(20))
{
    QVBoxLayout *column = middle_of(this, 52);
    auto *row = new QHBoxLayout;
    password->setPlaceholderText("Password");
    password->setAccessibleName("Password");
    problem->hide();
    row->setSpacing(10);
    row->addWidget(password, 1);
    row->addWidget(button);
    column->addWidget(new Emblem, 0, Qt::AlignCenter);
    column->addSpacing(8);
    column->addWidget(name);
    column->addWidget(about);
    column->addWidget(place);
    column->addSpacing(20);
    column->addWidget(missing);
    column->addWidget(problem);
    column->addWidget(use_key);
    column->addLayout(row);
    column->addSpacing(2);
    column->addWidget(save);
    column->addSpacing(12);
    auto *last = new QGridLayout;               /* one or the other */
    last->addWidget(spinner, 0, 0, Qt::AlignCenter);
    last->addWidget(reset, 0, 0, Qt::AlignCenter);
    column->addLayout(last);
    QSizePolicy keep = spinner->sizePolicy();
    keep.setRetainSizeWhenHidden(true);
    spinner->setSizePolicy(keep);

    connect(password, &QLineEdit::returnPressed, this, [this] { unlock(false); });
    connect(button, &QPushButton::clicked, this, [this] { unlock(false); });
    connect(use_key, &QPushButton::clicked, this, [this] { unlock(true); });
    connect(reset, &QPushButton::clicked, this, [this] { vault_act(tv, "reset"); });
    connect(&step, &QTimer::timeout, this, [this] { showStep(); });
    on_signal(v, "changed", this, [this] { showState(); });
    showState();
}

void LockedPage::takeFocus()
{
    (use_key->isVisibleTo(this) ? (QWidget *)use_key : password)->setFocus();
}

void LockedPage::showStep()
{
    const int done = g_atomic_int_get(&tv->step_done), all = g_atomic_int_get(&tv->step_total);
    if (!tv->busy || !tv->step) {
        step.stop();
        button->setText("Unlock");
    } else if (all > 0) {
        button->setText(QStringLiteral("%1… %2 %").arg(tv->step)
                            .arg(int(qMin(100.0, 100.0 * done / all))));
    } else {
        button->setText(QStringLiteral("%1…").arg(tv->step));
    }
}

void LockedPage::showState()
{
    const bool there = vault_is_there(tv);
    const bool key = tv->has_saved_key && settings.allow_saved_keys;
    QStringList kinds(vault_type_name(tv->type));
    if (tv->packed)
        kinds << "one file";
    if (tv->repair)
        kinds << "repair data";
    if (tv->read_only)
        kinds << "read-only";
    name->setText(QString::fromUtf8(tv->name));
    place->setText(take(home_relative(tv->path)));
    about->setText(kinds.join(" · "));
    if (tv->busy && tv->step && !step.isActive())
        step.start(100);
    showStep();
    if (tv->busy && button->hasFocus())
        password->setFocus();       /* it would go somewhere else */
    missing->setVisible(!there);
    spinner->setVisible(tv->busy);
    password->setEnabled(there);
    password->setReadOnly(tv->busy);
    button->setEnabled(!tv->busy && there);
    button->setDefault(!key);
    use_key->setEnabled(!tv->busy && there);
    use_key->setDefault(key);
    use_key->setVisible(key);
    save->setVisible(settings.allow_saved_keys && !key);
    reset->setVisible(tv->type == VAULT_GOCRYPTFS && !tv->busy);
}

void LockedPage::unlock(bool with_key)
{
    const Secret typed(password);
    if (tv->busy)
        return;
    if (!with_key && password->text().isEmpty()) {
        password->setFocus();
        return;
    }
    problem->hide();
    tf_vault_unlock(tv, with_key ? nullptr : (const char *)typed, save->isChecked(), flags,
                    [](TfVault *, GError *error, gpointer p) {
                        std::unique_ptr<QPointer<LockedPage>> page((QPointer<LockedPage> *)p);
                        if (!error)
                            guard_activity();
                        if (*page)
                            (*page)->ended(error);
                    }, new QPointer<LockedPage>(this));
}

void LockedPage::ended(const GError *error)
{
    if (!error) {
        wipe(password);
        return;
    }
    if (vault_can_overrule(error)) {
        vault_tell_error(tv, error);
        return;                     /* keeps the password for another try */
    }
    problem->setText(QString::fromUtf8(error->message));
    problem->show();
    password->setFocus();
    password->selectAll();
}

void LockedPage::retry(VaultOpenFlags more)
{
    flags = VaultOpenFlags(flags | more);
    unlock(password->text().isEmpty());
}

Page *locked_page(TfVault *tv)
{
    return new LockedPage(tv);
}

/* ======================================================================== */
/* Without any vault                                                         */
/* ======================================================================== */

class WelcomePage : public PlainPage {
public:
    WelcomePage();
    void takeFocus() override { create->setFocus(); }
private:
    QPushButton *create;
};

WelcomePage::WelcomePage()
    : PlainPage(Welcome, nullptr), create(new QPushButton(::icon("add"), "Create a vault"))
{
    QVBoxLayout *column = middle_of(this, 70);
    auto *sign = centered(new QLabel);
    auto *row = new QHBoxLayout;
    auto *add = new QPushButton(::icon("document-open-folder"), "Add an existing one");
    auto *file = new LinkButton("Open a vault file (.tuxvault)");
    sign->setPixmap(QIcon(":/icons/app.png").pixmap(QSize(128, 128), devicePixelRatioF()));
    create->setDefault(true);
    row->setSpacing(12);
    row->addStretch();
    row->addWidget(create);
    row->addWidget(add);
    row->addStretch();
    column->addWidget(sign);
    column->addSpacing(8);
    column->addWidget(centered(heading("Welcome to TuxFS", 1.8)));
    column->addWidget(new Paragraph(
        "A vault is a folder of encrypted files, in the gocryptfs or CryFS format. You can "
        "look at them right here without a decrypted copy ever touching the disk, or mount "
        "the vault as a normal folder."));
    column->addSpacing(20);
    column->addLayout(row);
    column->addSpacing(4);
    column->addWidget(file, 0, Qt::AlignCenter);
    connect(create, &QPushButton::clicked, this, [] { front_form(FORM_CREATE, nullptr); });
    connect(add, &QPushButton::clicked, this, [] { add_existing_show(); });
    connect(file, &QPushButton::clicked, this, [] { add_file_show(); });
}

Page *welcome_page()
{
    return new WelcomePage;
}
