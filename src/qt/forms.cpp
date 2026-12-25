/* TuxFS - forms: creating and adding vaults, passwords, recovery keys.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

/* ======================================================================== */
/* A dialog with fields, a line for errors and a button that takes a while   */
/* ======================================================================== */

/* How good a password is. Not every style would let us choose the colour of its own bars. */
class Meter : public QWidget {
public:
    Meter() { setFixedHeight(6); }
    void show(double how_much, PasswordLevel level)
    {
        part = how_much;
        colour = level == PASSWORD_WEAK   ? QColor(0xda, 0x44, 0x53)
                 : level == PASSWORD_FAIR ? QColor(0xf6, 0x74, 0x00) : QColor(0x27, 0xae, 0x60);
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        QColor back = palette().color(QPalette::WindowText);
        const QRect full(0, 0, int(width() * part), height());
        back.setAlphaF(0.18f);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(back);
        p.drawRoundedRect(rect(), 3, 3);
        p.setBrush(colour);
        if (part > 0)
            p.drawRoundedRect(QStyle::visualRect(layoutDirection(), rect(), full), 3, 3);
    }
private:
    double part = 0;
    QColor colour;
};

class Entries : public Dialog {
public:
    Entries(const QString &title, const QString &body, const QString &ok, TfVault *tv);
    std::function<void()> submit;
    /* One below the other, each with its label. */
    void field(const QString &label, QWidget *w) { fields->addRow(label, w); }
    void addNewPassword(const QString &label);
    void addMore(const QString &title);         /* the fields after this unfold */
    bool newPasswordOk();
    void begin(QWidget *first);                 /* shows it */
    void fail(const QString &why, QWidget *where = nullptr);
    void work();                                /* until over() is called */
    void over(const GError *error);
    /* For the shared part, with the form as data. */
    static void answered(TfVault *, const char *, GError *error, gpointer form)
    {
        ((Entries *)form)->over(error);
    }
    void reject() override;
    const Ref<TfVault> tv;
    Secret password() const { return Secret(first); }
protected:
    void pressed(int button) override;
private:
    void judge();
    void showMore(bool on);
    QFormLayout  *fields;
    QWidget      *all;
    MessageBar   *problem;
    Spinner      *spinner;
    PasswordEdit *first = nullptr, *again = nullptr;
    Meter        *meter = nullptr;
    QLabel       *verdict = nullptr;
    QPointer<QWidget> focus;                    /* had it before the work began */
    int           more_from = INT_MAX;          /* the first row that unfolds */
    bool          busy = false;
};

Entries::Entries(const QString &title, const QString &body, const QString &ok, TfVault *v)
    : Dialog(title, body, {"Cancel", ok}, nullptr, NoIcon), tv(v), all(new QWidget),
      problem(new MessageBar(MessageBar::Bad, {})), spinner(new Spinner)
{
    fields = new QFormLayout(all);
    fields->setContentsMargins(0, 0, 0, 0);
    fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    add(all);
    outer->insertWidget(1, problem);
    problem->hide();
    row->insertWidget(0, spinner);
    spinner->hide();
}

void Entries::begin(QWidget *start)
{
    showMore(false);
    start->setFocus();
    open();
}

void Entries::fail(const QString &why, QWidget *where)
{
    problem->setText(why);
    problem->show();
    if (where)
        where->setFocus();
}

void Entries::work()
{
    busy = true;
    focus = QApplication::focusWidget();
    spinner->show();
    all->setEnabled(false);
    for (QPushButton *b : buttons)
        b->setEnabled(false);
}

/* Shows what went wrong, or closes the form. */
void Entries::over(const GError *error)
{
    busy = false;
    spinner->hide();
    all->setEnabled(true);
    for (QPushButton *b : buttons)
        b->setEnabled(true);
    if (error)
        fail(QString::fromUtf8(error->message), focus);
    else
        accept();
}

void Entries::pressed(int button)
{
    if (busy)
        return;
    if (!button) {
        reject();
        return;
    }
    problem->hide();
    submit();
}

void Entries::reject()
{
    if (!busy)
        Dialog::reject();
}

void Entries::judge()
{
    PasswordLevel level;
    double part;
    verdict->setText(QString::fromUtf8(password_judge(password(), &part, &level)));
    meter->show(part, level);
}

void Entries::addNewPassword(const QString &label)
{
    auto *box = new QWidget, *how = new QWidget;
    auto *column = new QVBoxLayout(box);
    auto *line = new QHBoxLayout(how);
    first = new PasswordEdit;
    again = new PasswordEdit;
    meter = new Meter;
    verdict = small_label();
    verdict->setWordWrap(false);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(2);
    column->addWidget(first);
    column->addWidget(how);
    line->setContentsMargins(0, 0, 0, 0);
    line->addWidget(meter, 1);
    line->addWidget(verdict);
    first->setAccessibleName(label);
    again->setAccessibleName("Repeat it");
    field(label, box);
    field("Repeat it", again);
    connect(first, &QLineEdit::textChanged, this, [this] { judge(); });
    judge();
}

bool Entries::newPasswordOk()
{
    if (first->text().isEmpty())
        fail("Please choose a password.", first);
    else if (first->text() != again->text())
        fail("The passwords do not match.", again);
    else
        return true;
    return false;
}

void Entries::addMore(const QString &title)
{
    auto *more = new Unfolder(title);
    field({}, more);
    more_from = fields->rowCount();
    connect(more, &QToolButton::toggled, this, [this](bool on) { showMore(on); });
}

void Entries::showMore(bool on)
{
    for (int i = more_from; i < fields->rowCount(); i++)
        fields->setRowVisible(i, on);
}

static PasswordEdit *password_field(Entries *f, const QString &label)
{
    auto *e = new PasswordEdit;
    e->setAccessibleName(label);
    f->field(label, e);
    return e;
}

/* ======================================================================== */
/* Recovery key                                                              */
/* ======================================================================== */

/* In two lines of four groups. Breaking it anywhere else would only confuse. */
class KeyText : public SecretText {
public:
    explicit KeyText(const QString &key);
    ~KeyText() override { clipboard_forget(&owner); }
protected:
    QString plain(QString text) const override
    {
        return text.remove(QChar::ParagraphSeparator);
    }
private:
    static const char owner;        /* of what was copied out of it, not with the button */
};
const char KeyText::owner = 0;

KeyText::KeyText(const QString &key) : SecretText(&owner)
{
    document()->setDocumentMargin(8);
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    const QFontMetrics fm(font());
    const int edges = 2 * (frameWidth() + 8);
    setReadOnly(true);
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setTabChangesFocus(true);
    setLineWrapMode(NoWrap);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setPlainText(key.size() == 71 ? key.left(36) + '\n' + key.mid(36) : key);
    setFixedHeight(2 * fm.lineSpacing() + edges + 4);
    setMinimumWidth(fm.horizontalAdvance(QString(37, '0')) + edges);
    setAccessibleName("Recovery key");
}

static void show_key(TfVault *tv, const char *key, bool fresh)
{
    static const char owner = 0;
    const QString text = QString::fromUtf8(key);
    auto *box = new QWidget;
    auto *column = new QVBoxLayout(box);
    auto *shown = new KeyText(text);
    auto *copy = new QPushButton(QIcon::fromTheme("edit-copy"), "Copy");
    column->setContentsMargins(0, 0, 0, 0);
    column->addWidget(shown);
    column->addWidget(copy, 0, Qt::AlignLeft);
    QObject::connect(copy, &QPushButton::clicked, copy, [copy, text] {
        copy_secret(text, &owner, 60);
        copy->setText("Copied for a minute");
    });
    auto *d = new Dialog(QStringLiteral("Recovery key of “%1”").arg(tv->name),
                         "This opens the vault if the password is forgotten, or if "
                         "gocryptfs.conf is lost. Write it down and keep it away from this "
                         "computer: whoever has it can read everything.",
                         {fresh ? "I have kept it safe" : "Close"}, nullptr);
    d->add(box);
    d->open();
}

static void recovery_show(TfVault *tv)
{
    auto *f = new Entries("Show the recovery key",
                       "Enter the password to see the key that opens this vault without it.",
                       "Show", tv);
    PasswordEdit *old = password_field(f, "Password");
    f->submit = [f, old] {
        f->work();
        vault_ask_recovery_key(f->tv, Secret(old),
                               [](TfVault *v, const char *key, GError *error, gpointer form) {
                                   if (!error)
                                       show_key(v, key, false);
                                   ((Entries *)form)->over(error);
                               }, f);
    };
    f->begin(old);
}

/* ======================================================================== */
/* Changing and resetting the password                                       */
/* ======================================================================== */

static void password_show(TfVault *tv)
{
    auto *f = new Entries("Change the password",
                       "The files stay as they are; only the key to them is locked anew. "
                       "Copies of the vault made earlier still open with the old password.",
                       "Change", tv);
    PasswordEdit *old = password_field(f, "Current password");
    f->addNewPassword("New password");
    f->submit = [f, old] {
        if (!f->newPasswordOk())
            return;
        f->work();
        vault_set_password(f->tv, Secret(old), f->password(), Entries::answered, f);
    };
    f->begin(old);
}

static void reset_show(TfVault *tv)
{
    auto *f = new Entries("Set a new password",
                       "This takes the recovery key you were shown when the vault was "
                       "created. Without the key or the password, nobody can open it, TuxFS "
                       "included.", "Set password", tv);
    auto *key = new QLineEdit;
    key->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    key->setPlaceholderText("xxxxxxxx-xxxxxxxx-…");
    key->setAccessibleName("Recovery key");
    key->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
    f->field("Recovery key", key);
    QObject::connect(f, &QDialog::finished, key, [key] { wipe(key); });
    f->addNewPassword("New password");
    f->submit = [f, key] {
        if (key->text().isEmpty()) {
            f->fail("Please enter the recovery key.", key);
            return;
        }
        if (!f->newPasswordOk())
            return;
        f->work();
        vault_reset_with_key(f->tv, Secret(key), f->password(), Entries::answered, f);
    };
    f->begin(key);
}

/* ======================================================================== */
/* Creating a vault                                                          */
/* ======================================================================== */

class CreateForm : public Entries {
public:
    CreateForm();
private:
    void create();
    void showPlace();
    void showCiphers();
    void askPlace();
    static QWidget *choice(QRadioButton *b, const QString &text);
    VaultType type() const { return cryfs->isChecked() ? VAULT_CRYFS : VAULT_GOCRYPTFS; }
    QByteArray    folder = g_get_home_dir();    /* the one it goes into */
    QLineEdit    *name;
    QLabel       *place;
    QRadioButton *in_folder, *in_file, *gocryptfs, *cryfs;
    QCheckBox    *save, *plain_names, *repair;
    QComboBox    *cipher;
};

QWidget *CreateForm::choice(QRadioButton *b, const QString &text)
{
    auto *box = new QWidget;
    auto *column = new QVBoxLayout(box);
    QLabel *about = small_label(text);
    const QStyle *s = b->style();
    about->setIndent(0);
    about->setContentsMargins(s->pixelMetric(QStyle::PM_ExclusiveIndicatorWidth) +
                                  s->pixelMetric(QStyle::PM_RadioButtonLabelSpacing), 0, 0, 0);
    b->setAccessibleDescription(text);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addWidget(b);
    column->addWidget(about);
    return box;
}

CreateForm::CreateForm()
    : Entries("Create a vault", {}, "Create", nullptr), name(new QLineEdit),
      place(small_label()), in_folder(new QRadioButton("A folder")),
      in_file(new QRadioButton("One file")), gocryptfs(new QRadioButton("gocryptfs")),
      cryfs(new QRadioButton("CryFS")), save(new QCheckBox("Save the key in the keyring")),
      plain_names(new QCheckBox("Leave file names readable")),
      repair(new QCheckBox("Keep repair data (about 10 % more space)")),
      cipher(new QComboBox)
{
    auto *where = new QWidget, *kinds = new QWidget, *formats = new QWidget;
    auto *line = new QHBoxLayout(where), *row_of_kinds = new QHBoxLayout(kinds);
    auto *column = new QVBoxLayout(formats);
    auto *change = new QPushButton("Change place…");
    auto *kind = new QButtonGroup(this), *format = new QButtonGroup(this);
    name->setPlaceholderText("For example: Personal");
    name->setAccessibleName("Name");
    place->setWordWrap(false);
    place->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    line->setContentsMargins(0, 0, 0, 0);
    line->addWidget(place, 1);
    line->addWidget(change);
    field("Name", name);
    field({}, where);

    in_folder->setToolTip("The usual way. Every program for these formats can use it.");
    in_file->setToolTip("Easy to move or to send. Takes longer to open and to lock.");
    row_of_kinds->setContentsMargins(0, 0, 0, 0);
    row_of_kinds->addWidget(in_folder);
    row_of_kinds->addWidget(in_file);
    row_of_kinds->addStretch();
    in_folder->setChecked(true);
    kind->addButton(in_folder);
    kind->addButton(in_file);
    field("Keep it in", kinds);

    column->setContentsMargins(0, 0, 0, 0);
    column->addWidget(choice(gocryptfs, "Fast. Hides names and contents, but not file sizes "
                                        "and how folders are nested."));
    column->addWidget(choice(cryfs, "Slower. Also hides sizes and folder structure, and "
                                    "notices when old files are put back."));
    gocryptfs->setChecked(true);
    format->addButton(gocryptfs);
    format->addButton(cryfs);
    field("Format", formats);

    addNewPassword("Password");
    save->setToolTip("Unlock without the password while you are logged in. What is stored is a "
                     "key derived from the password, not the password.");
    field({}, save);
    save->setVisible(settings.allow_saved_keys);

    cipher->setAccessibleName("Cipher");
    repair->setToolTip("Brings damaged files back, for example when a disk begins to fail.");
    addMore("More options");
    field("Cipher", cipher);
    field({}, plain_names);
    field({}, repair);

    connect(name, &QLineEdit::textChanged, this, [this] { showPlace(); });
    connect(in_file, &QRadioButton::toggled, this, [this] { showPlace(); });
    connect(cryfs, &QRadioButton::toggled, this, [this] { showCiphers(); });
    connect(change, &QPushButton::clicked, this, [this] { askPlace(); });
    submit = [this] { create(); };
    showPlace();
    showCiphers();
    begin(name);
}

void CreateForm::showPlace()
{
    g_autofree char *path = vault_place(folder, name->text().toUtf8(), in_file->isChecked());
    place->setText(take(home_relative(path ? path : folder.constData())));
    place->setToolTip(place->text());
}

void CreateForm::askPlace()
{
    choose_files(QFileDialog::Directory, "Where should the vault go?", {}, {},
                 [this](const QStringList &paths) {
                     if (!paths.isEmpty())
                         folder = QFile::encodeName(paths[0]);
                     showPlace();
                 });
}

void CreateForm::showCiphers()
{
    cipher->clear();
    for (const char *const *c = vault_ciphers(type()); *c; c++)
        cipher->addItem(type() == VAULT_CRYFS ? QString(*c).toUpper() : QString(*c));
    plain_names->setVisible(type() == VAULT_GOCRYPTFS);
}

void CreateForm::create()
{
    const QByteArray called = name->text().toUtf8();
    const Secret secret = password();
    if (called.isEmpty()) {
        fail("Please give the vault a name.", name);
        return;
    }
    if (!newPasswordOk())
        return;
    NewVault n = {};
    n.name = called;
    n.folder = folder;
    n.packed = in_file->isChecked();
    n.password = secret;
    n.type = type();
    n.cipher = vault_ciphers(n.type)[cipher->currentIndex()];
    n.plaintext_names = plain_names->isChecked();
    n.save_key = save->isChecked();
    n.repair = repair->isChecked() ? 10 : 0;
    work();
    vault_make(&n, [](TfVault *made, const char *key, GError *error, gpointer form) {
        auto *f = (CreateForm *)form;
        if (key)
            show_key(made, key, true);
        f->over(error);
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME))
            f->name->setFocus();
    }, this);
}

/* ======================================================================== */
/* Adding an existing one                                                    */
/* ======================================================================== */

static void add_chosen(const QStringList &paths)
{
    if (!paths.isEmpty())
        vaults_add_path(QFile::encodeName(paths[0]));
}

void add_existing_show()
{
    choose_files(QFileDialog::Directory, "Choose the folder of an existing vault", {}, {},
                 add_chosen);
}

void add_file_show()
{
    choose_files(QFileDialog::ExistingFile, "Choose a vault file", {},
                 {"Vault files (*" PACK_SUFFIX ")", "All files (*)"}, add_chosen);
}

/* ======================================================================== */
/* Another name, and how much repair data to keep                            */
/* ======================================================================== */

static void repair_data_show(TfVault *v)
{
    bool have;
    const QString about = take(repair_about(v, &have));
    auto *box = new QWidget;
    auto *form = new QFormLayout(box);
    auto *amount = new QComboBox;
    QStringList labels = {"Cancel", "OK"};
    int now = 0;
    for (int i = 0; repair_amounts[i] >= 0; i++) {
        amount->addItem(i ? QStringLiteral("%1 % of the size").arg(repair_amounts[i]) : "None");
        now = v->repair >= repair_amounts[i] ? i : now;
    }
    amount->setCurrentIndex(now);
    amount->setAccessibleName("Extra space");
    form->setContentsMargins(0, 0, 0, 0);
    form->addRow("Extra space", amount);
    if (have)
        labels.insert(1, "Check and repair…");
    auto *d = new Dialog(QStringLiteral("Repair data for “%1”").arg(v->name),
                         "If a part of the vault gets damaged, by a failing disk for example, "
                         "this brings it back. It is made from the encrypted files, for any "
                         "kind of vault. It does not replace a backup.", labels,
                         [=, tv = Ref<TfVault>(v)](int response) {
                             if (response == (have ? 2 : 1))
                                 repair_choose(tv, repair_amounts[amount->currentIndex()]);
                             else if (have && response == 1)
                                 repair_check(tv);
                         }, Dialog::NoIcon);
    d->add(box);
    d->add(small_label(about));
    d->open();
}

void front_form(Form form, TfVault *tv)
{
    switch (form) {
    case FORM_CREATE:
        new CreateForm;
        break;
    case FORM_RENAME:
        ask_name(nullptr, "Name of this vault", QString::fromUtf8(tv->name), -1, "Rename",
                 [v = Ref<TfVault>(tv)](const QString &name) {
                     vault_rename_to(v, name.toUtf8());
                 });
        break;
    case FORM_PASSWORD:
        password_show(tv);
        break;
    case FORM_RECOVERY:
        recovery_show(tv);
        break;
    case FORM_RESET:
        reset_show(tv);
        break;
    case FORM_REPAIR_DATA:
        repair_data_show(tv);
        break;
    }
}
