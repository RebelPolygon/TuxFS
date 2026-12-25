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

/* ======================================================================== */
/* A locked vault                                                            */
/* ======================================================================== */

class LockedPage : public Page {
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
    QLabel      *name, *place, *about;
    MessageBar  *missing, *problem;
    QPushButton *use_key, *button, *reset;
    PasswordEdit *password;
    QCheckBox   *save;
    Spinner     *spinner;
    QTimer       step;                          /* while there is progress to show */
    VaultOpenFlags flags = VaultOpenFlags(0);
};

LockedPage::LockedPage(TfVault *v)
    : Page(Locked, v, ""), name(centered(heading({}, 1.5))), place(centered(small_label())),
      about(centered(small_label())),
      missing(new MessageBar(MessageBar::Warning,
                             v->packed
                                 ? "The vault's file is not there. Is a drive not connected, "
                                   "or was it moved?"
                                 : "The vault's folder is not there. Is a drive not "
                                   "connected, or was it moved?")),
      problem(new MessageBar(MessageBar::Bad, {})),
      use_key(new QPushButton(::icon("key"), "Unlock with the saved key")),
      button(new QPushButton("Unlock")), reset(new QPushButton("Forgot the password?")),
      password(new PasswordEdit), save(new QCheckBox("Save the key in the keyring")),
      spinner(new Spinner(20))
{
    QVBoxLayout *column = middle_of(this, 48);
    auto *sign = centered(new QLabel);
    auto *row = new QHBoxLayout;
    const QIcon folder = QIcon::fromTheme("folder-encrypted", ::icon("lock"));
    sign->setPixmap(folder.pixmap(QSize(64, 64), devicePixelRatioF()));
    password->setPlaceholderText("Password");
    password->setAccessibleName("Password");
    reset->setFlat(true);
    problem->hide();
    row->addWidget(password, 1);
    row->addWidget(button);
    for (QWidget *w : {(QWidget *)sign, (QWidget *)name, (QWidget *)place, (QWidget *)about})
        column->addWidget(w);
    column->addSpacing(8);
    column->addWidget(missing);
    column->addWidget(problem);
    column->addWidget(use_key);
    column->addLayout(row);
    column->addWidget(save);
    column->addWidget(spinner, 0, Qt::AlignCenter);
    column->addWidget(reset, 0, Qt::AlignCenter);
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
    reset->setVisible(tv->type == VAULT_GOCRYPTFS);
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

class WelcomePage : public Page {
public:
    WelcomePage();
    void takeFocus() override { create->setFocus(); }
private:
    QPushButton *create;
};

WelcomePage::WelcomePage()
    : Page(Welcome, nullptr, ""), create(new QPushButton(::icon("add"), "Create a vault"))
{
    QVBoxLayout *column = middle_of(this, 70);
    auto *sign = centered(new QLabel);
    auto *row = new QHBoxLayout;
    auto *add = new QPushButton(::icon("document-open-folder"), "Add an existing one");
    auto *file = new QPushButton("Open a vault file (.tuxvault)");
    sign->setPixmap(QIcon(":/icons/app.png").pixmap(QSize(128, 128), devicePixelRatioF()));
    create->setDefault(true);
    file->setFlat(true);
    row->addStretch();
    row->addWidget(create);
    row->addWidget(add);
    row->addStretch();
    column->addWidget(sign);
    column->addWidget(centered(heading("Welcome to TuxFS", 1.6)));
    column->addWidget(centered(text_label(
        "A vault is a folder of encrypted files, in the gocryptfs or CryFS format. You can "
        "look at them right here without a decrypted copy ever touching the disk, or mount "
        "the vault as a normal folder.")));
    column->addSpacing(12);
    column->addLayout(row);
    column->addWidget(file, 0, Qt::AlignCenter);
    connect(create, &QPushButton::clicked, this, [] { front_form(FORM_CREATE, nullptr); });
    connect(add, &QPushButton::clicked, this, [] { add_existing_show(); });
    connect(file, &QPushButton::clicked, this, [] { add_file_show(); });
}

Page *welcome_page()
{
    return new WelcomePage;
}
