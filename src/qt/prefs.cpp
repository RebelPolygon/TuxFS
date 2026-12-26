/* TuxFS - the settings, what this program is, and the overview of keyboard shortcuts.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

/* ======================================================================== */
/* Settings                                                                  */
/* ======================================================================== */

/* Pages at the left, and nothing changes before "OK" or "Apply". */
class Prefs : public QDialog {
public:
    Prefs();
    void refresh();                             /* what was changed elsewhere */
private:
    QVBoxLayout *addPage(const char *icon, const char *themed, const QString &title);
    QCheckBox *addCheck(QVBoxLayout *to, const QString &title, const QString &text,
                        bool *setting);
    void addIdle(QVBoxLayout *to);
    void addMountDir(QVBoxLayout *to);
    void addAutostart(QVBoxLayout *to);
    void addLauncher(QVBoxLayout *to);
    void addTray(QVBoxLayout *to);
    QComboBox *addChoice(QVBoxLayout *to, const QString &title, const QStringList &all,
                         const QString &text, QLabel **about = nullptr);
    void showMountDir();
    void changed() { buttons->button(QDialogButtonBox::Apply)->setEnabled(true); }
    void apply();
    QListWidget      *list;
    QStackedWidget   *pages;
    QDialogButtonBox *buttons;
    struct Check {
        QCheckBox *box;
        bool      *setting, was;                /* when the box was last set by us */
    };
    QList<Check>      checks;
    QComboBox        *idle, *look;
    QLabel           *look_note;
    QCheckBox        *autostart = nullptr, *launcher = nullptr, *closing;
    QLineEdit        *mount_place;
    /* As it is chosen here, and as it was last time. */
    QByteArray        mount_dir = settings.mount_dir, mount_was = mount_dir;
    int               idle_was = 0, look_was = settings.tray;
};

static const int idle_minutes[] = {0, 1, 2, 5, 10, 15, 30, 60, 120, 240};

/* The number of the longest time that is not longer than this. */
static int idle_choice(int minutes)
{
    int found = 0;
    for (int i = 0; i < int(G_N_ELEMENTS(idle_minutes)); i++)
        if (minutes >= idle_minutes[i])
            found = i;
    return found;
}

/* An icon, and the title beside it. */
class PageDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    enum { ICON = 22, PAD = 10, EDGE = 8 };
    QSize sizeHint(const QStyleOptionViewItem &o, const QModelIndex &) const override
    {
        return QSize(100, qMax(int(ICON), o.fontMetrics.height()) + 2 * PAD);
    }
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override
    {
        const auto *view = static_cast<const QWidget *>(parent());
        const QRect row = o.rect.adjusted(EDGE, 1, -EDGE, -1);
        const auto place = [&](int left, int w) {
            return QStyle::visualRect(o.direction, row,
                                      QRect(row.x() + left, row.y(), w, row.height()));
        };
        draw_row(p, row, view->palette(), o.state & QStyle::State_Selected,
                 o.state & QStyle::State_MouseOver, true);
        const int side = o.decorationSize.width() > 0 ? int(ICON) : 0;
        qvariant_cast<QIcon>(i.data(Qt::DecorationRole))
            .paint(p, QStyle::alignedRect(o.direction, Qt::AlignCenter, QSize(side, side),
                                          place(PAD, ICON)));
        p->setPen(view->palette().color(QPalette::Active, QPalette::WindowText));
        p->drawText(place(2 * PAD + ICON, row.width() - 3 * PAD - ICON),
                    int(QStyle::visualAlignment(o.direction, Qt::AlignLeft)) | Qt::AlignVCenter |
                        Qt::TextSingleLine, i.data().toString());
    }
};

QVBoxLayout *Prefs::addPage(const char *own, const char *themed, const QString &title)
{
    auto *scroll = new QScrollArea;
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    new QListWidgetItem(QIcon::fromTheme(themed, icon(own)), title, list);
    column->setContentsMargins(26, 20, 26, 20);
    column->setSpacing(8);
    column->addWidget(heading(title, 1.5));
    column->addSpacing(8);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(page);
    pages->addWidget(scroll);
    return column;
}

/* What it is about is told right below it. */
static QLabel *add_with(QVBoxLayout *to, QWidget *what, QLayout *row, const QString &text)
{
    const QStyle *s = what->style();
    auto *both = new QVBoxLayout;
    both->setSpacing(2);
    if (row)
        both->addLayout(row);
    else
        both->addWidget(what);
    QLabel *about = nullptr;
    if (!text.isEmpty()) {
        about = small_label(text);
        if (!row)
            about->setContentsMargins(s->pixelMetric(QStyle::PM_IndicatorWidth) +
                                          s->pixelMetric(QStyle::PM_CheckBoxLabelSpacing), 0,
                                      0, 0);
        what->setAccessibleDescription(text);
        both->addWidget(about);
    }
    to->addLayout(both);
    to->addSpacing(8);
    return about;
}

QCheckBox *Prefs::addCheck(QVBoxLayout *to, const QString &title, const QString &text,
                           bool *setting)
{
    auto *box = new QCheckBox(title);
    if (setting) {
        box->setChecked(*setting);
        checks << Check{box, setting, *setting};
    }
    connect(box, &QCheckBox::toggled, this, [this] { changed(); });
    add_with(to, box, nullptr, text);
    return box;
}

/* One of several, in the same line as the title. */
QComboBox *Prefs::addChoice(QVBoxLayout *to, const QString &title, const QStringList &all,
                            const QString &text, QLabel **about)
{
    auto *row = new QHBoxLayout;
    auto *name = new QLabel(title);
    auto *box = new QComboBox;
    box->addItems(all);
    name->setBuddy(box);
    row->setSpacing(12);
    row->addWidget(name);
    row->addWidget(box);
    row->addStretch();
    QLabel *l = add_with(to, box, row, text);
    if (about)
        *about = l;
    return box;
}

void Prefs::addIdle(QVBoxLayout *to)
{
    idle = addChoice(to, "Lock vaults that are not used",
                     {"Never", "1 minute", "2 minutes", "5 minutes", "10 minutes", "15 minutes",
                      "30 minutes", "1 hour", "2 hours", "4 hours"},
                     "Counts from the last click, key or access to a file.");
    idle_was = idle_choice(settings.idle_minutes);
    idle->setCurrentIndex(idle_was);
    connect(idle, &QComboBox::currentIndexChanged, this, [this] { changed(); });
}

void Prefs::addTray(QVBoxLayout *to)
{
    QStringList all;
    for (int i = 0; tray_looks[i]; i++)
        all << tray_looks[i];
    look = addChoice(to, "Icon in the system tray", all, tray_about(), &look_note);
    look->setCurrentIndex(look_was);
    closing = addCheck(to, "Closing the window minimizes it to the tray",
                       "Vaults then stay open until you lock them or quit. Otherwise, closing "
                       "locks them all.", &settings.close_to_tray);
    closing->setEnabled(tray_has_place());
    /* One does not go without the other. */
    connect(look, &QComboBox::activated, this, [this](int i) {
        if (i == TRAY_OFF)
            closing->setChecked(false);
        changed();
    });
    connect(closing, &QCheckBox::clicked, this, [this](bool on) {
        if (on && look->currentIndex() == TRAY_OFF)
            look->setCurrentIndex(TRAY_PANEL);
    });
}

void Prefs::addAutostart(QVBoxLayout *to)
{
    if (!autostart_possible())
        return;
    autostart = addCheck(to, "Start when you log in",
                         "Opens and mounts the vaults whose menu says so. The window only "
                         "appears if one needs a password.", nullptr);
    autostart->setChecked(autostart_get());
}

void Prefs::showMountDir()
{
    g_autofree char *usual = g_build_filename(g_get_home_dir(), "Vaults", nullptr);
    mount_place->setText(take(home_relative(mount_dir.isEmpty() ? usual
                                                                : mount_dir.constData())));
}

void Prefs::addLauncher(QVBoxLayout *to)
{
    if (!launcher_possible())
        return;
    launcher = addCheck(to, "Entry in the applications menu",
                        "Then the desktop also knows the icon of this AppImage, and that it "
                        "opens vault files.", nullptr);
    launcher->setChecked(launcher_get());
}

void Prefs::addMountDir(QVBoxLayout *to)
{
    auto *row = new QHBoxLayout;
    auto *change = new QPushButton(icon("folder"), "Choose…");
    mount_place = new QLineEdit;
    mount_place->setReadOnly(true);
    mount_place->setFocusPolicy(Qt::ClickFocus);
    mount_place->setAccessibleName("Folder for mounted vaults");
    change->setAccessibleName("Change the folder for mounted vaults");
    connect(change, &QPushButton::clicked, this, [this] {
        choose_files(QFileDialog::Directory, "Folder for mounted vaults", "Use this folder", {},
                     [this](const QStringList &paths) {
                         if (paths.isEmpty())
                             return;
                         mount_dir = QFile::encodeName(paths[0]);
                         showMountDir();
                         changed();
                     });
    });
    to->addWidget(new QLabel("Folder for mounted vaults"));
    row->setSpacing(10);
    row->addWidget(mount_place, 1);
    row->addWidget(change);
    to->addLayout(row);
    to->addSpacing(12);
    showMountDir();
}

Prefs::Prefs()
    : QDialog(win), list(new QListWidget), pages(new QStackedWidget),
      buttons(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply |
                                   QDialogButtonBox::Cancel))
{
    setAccessibleName("Settings");
    setAttribute(Qt::WA_DeleteOnClose);
    QVBoxLayout *p = addPage("folder", "system-file-manager", "Files");
    addCheck(p, "Previews of pictures and videos", "They are made in memory and never stored.",
             &settings.thumbnails);
    addCheck(p, "Size and items below the name",
             "The size of a file, or how many items a folder has.", &settings.details);
    addCheck(p, "Sizes of folders", "Adds up everything inside.", &settings.folder_sizes);
    addCheck(p, "Folders first", {}, &settings.folders_first);
    p->addStretch();

    p = addPage("lock", "system-lock-screen", "Locking");
    addIdle(p);
    addCheck(p, "Lock when the screen is locked", {}, &settings.lock_on_screen_lock);
    addCheck(p, "Lock before the computer sleeps", {}, &settings.lock_on_suspend);
    addCheck(p, "Keep running for mounted vaults",
             "Closing the window then leaves them usable. Otherwise it locks every vault.",
             &settings.stay_for_mounted);
    addAutostart(p);
    p->addStretch();

    p = addPage("sidebar", "preferences-desktop-plasma", "System tray");
    addTray(p);
    p->addStretch();

    p = addPage("unlock", "preferences-security", "What may leave the app");
    addCheck(p, "Mounting vaults as folders",
             "While mounted, every program you run can read the files.", &settings.allow_mount);
    addCheck(p, "Remove traces of mounted vaults",
             "Preview pictures and lists of recently used files that other programs make of "
             "them.", &settings.remove_traces);
    addCheck(p, "Opening files with other programs",
             "Such a program can use that file, but sees nothing else of the vault.",
             &settings.allow_open_with);
    addCheck(p, "Exporting files", {}, &settings.allow_export);
    addCheck(p, "Saving keys in the keyring",
             "Whoever can unlock your desktop session can then open the vault.",
             &settings.allow_saved_keys);
    p->addStretch();

    p = addPage("settings", "preferences-other", "Other");
    addMountDir(p);
    addCheck(p, "Offer to wipe imported originals",
             "Asks after each import whether the unencrypted files should go.",
             &settings.ask_to_wipe);
    addLauncher(p);
    p->addStretch();

    auto *all = new QHBoxLayout(this);
    auto *left = new QVBoxLayout, *right = new QVBoxLayout, *below = new QVBoxLayout;
    int widest = 0;
    for (int i = 0; i < list->count(); i++)
        widest = qMax(widest, fontMetrics().horizontalAdvance(list->item(i)->text()));
    setWindowTitle("Settings");
    list->setAccessibleName("Pages");
    list->setItemDelegate(new PageDelegate(list));
    list->setFrameShape(QFrame::NoFrame);
    list->setMouseTracking(true);
    list->viewport()->setBackgroundRole(QPalette::Window);
    list->setFixedWidth(widest + PageDelegate::ICON + 3 * PageDelegate::PAD +
                        2 * PageDelegate::EDGE + 8);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    left->setContentsMargins(0, 12, 0, 12);
    left->addWidget(list);
    connect(list, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
    list->setCurrentRow(0);
    all->setContentsMargins(0, 0, 0, 0);
    all->setSpacing(0);
    all->addLayout(left);
    all->addWidget(new Line(Qt::Vertical));
    all->addLayout(right, 1);
    right->setSpacing(0);
    right->addWidget(pages, 1);
    right->addWidget(new Line(Qt::Horizontal));
    right->addLayout(below);
    below->setContentsMargins(20, 14, 20, 14);
    below->addWidget(buttons);
    buttons->button(QDialogButtonBox::Apply)->setEnabled(false);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        apply();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this,
            [this] { apply(); });
    resize(104 * fontMetrics().averageCharWidth(), 31 * fontMetrics().height());
}

/* What the user has changed here, but not applied yet, stays. */
void Prefs::refresh()
{
    for (Check &c : checks) {
        const bool touched = c.box->isChecked() != c.was;
        const QSignalBlocker quiet(c.box);
        c.was = *c.setting;
        if (!touched)
            c.box->setChecked(c.was);
    }
    const QSignalBlocker quiet(idle);
    const bool other_time = idle->currentIndex() != idle_was, other_place = mount_dir != mount_was;
    idle_was = idle_choice(settings.idle_minutes);
    mount_was = settings.mount_dir;
    if (!other_time)
        idle->setCurrentIndex(idle_was);
    if (!other_place) {
        mount_dir = mount_was;
        showMountDir();
    }
    if (look->currentIndex() == look_was)
        look->setCurrentIndex(settings.tray);
    look_was = settings.tray;
    look_note->setText(tray_about());
    closing->setEnabled(tray_has_place());
}

void Prefs::apply()
{
    g_autoptr(GError) e = nullptr;
    for (Check &c : checks) {
        if (c.box->isChecked() != c.was)
            *c.setting = c.box->isChecked();
        c.was = *c.setting;
    }
    /* The other TuxFS may have changed what was not changed here. */
    if (idle->currentIndex() != idle_was)
        settings.idle_minutes = idle_minutes[idle->currentIndex()];
    if (look->currentIndex() != look_was)
        settings.tray = look->currentIndex();
    if (mount_dir != mount_was) {
        g_free(settings.mount_dir);
        settings.mount_dir = g_strdup(mount_dir);
    }
    idle_was = idle->currentIndex();
    look_was = look->currentIndex();
    mount_was = mount_dir;
    settings_save();
    settings_tell();
    if (autostart && autostart->isChecked() != autostart_get() &&
        !autostart_set(autostart->isChecked(), &e)) {
        toast("That did not work: %s", e->message);
        autostart->setChecked(autostart_get());
    }
    g_clear_error(&e);
    if (launcher && launcher->isChecked() != launcher_get() &&
        !launcher_set(launcher->isChecked(), &e)) {
        toast("That did not work: %s", e->message);
        launcher->setChecked(launcher_get());
    }
    QGuiApplication::setDesktopFileName(app_window_id(nullptr, 0));     /* of new windows */
    buttons->button(QDialogButtonBox::Apply)->setEnabled(false);
}

/* Shows a window of which there is only one. */
template <typename T> static T *show_once(bool make = true)
{
    static QPointer<T> open;
    if (!open && make)
        open = new T;
    if (open && make) {
        open->show();
        open->raise();
        open->activateWindow();
    }
    return open;
}

void prefs_show()
{
    show_once<Prefs>();
}

void prefs_refresh()
{
    if (Prefs *p = show_once<Prefs>(false))
        p->refresh();
}

/* ======================================================================== */
/* About                                                                     */
/* ======================================================================== */

void about_show()
{
    const struct {
        const char *title, *missing;
    } parts[] = {{"Mounting", mount_unavailable()},
                 {"Films and music", player_unavailable()},
                 {"PDF files", pdf_unavailable()},
                 {"HEIC, AVIF and JPEG XL pictures", pictures_unavailable()}};
    auto *box = new QWidget;
    auto *grid = new QGridLayout(box);
    int row = 1;
    grid->setContentsMargins(0, 10, 0, 0);
    grid->setHorizontalSpacing(10);
    grid->setColumnStretch(1, 1);
    grid->addWidget(text_label("Parts that need other packages", true), 0, 0, 1, 2);
    for (const auto &part : parts) {
        auto *sign = new QLabel;
        sign->setPixmap(icon(part.missing ? "warning" : "check").pixmap(16));
        grid->addWidget(sign, row, 0, Qt::AlignTop);
        grid->addWidget(text_label(part.title), row++, 1);
        grid->addWidget(small_label(part.missing ? QString::fromUtf8(part.missing)
                                                 : QStringLiteral("Available")), row++, 1);
    }
    auto *d = new Dialog("TuxFS " TUXFS_VERSION,
                         "A port of DroidFS for Linux. Free software under the GNU Affero "
                         "General Public License 3.", {"Close"}, nullptr, Dialog::NoIcon);
    d->addPicture(QIcon(":/icons/app.png"), 64);
    d->add(box);
    d->open();
}

/* ======================================================================== */
/* The overview of keyboard shortcuts                                        */
/* ======================================================================== */

/* As set_keys() takes them. A section has no keys. */
static const struct {
    const char *what, *keys;
} shortcuts[] = {
    {"Anywhere", nullptr},
    {"Create a vault", "Ctrl+N"},
    {"Add an existing vault", "Ctrl+O"},
    {"Lock the vault", "Ctrl+L"},
    {"Lock all vaults", "Ctrl+Shift+L"},
    {"Show or hide the list of vaults", "F9"},
    {"Menu, menu bar", "F10 Ctrl+M"},
    {"Full screen", "F11"},
    {"Settings", "Ctrl+,"},
    {"This overview", "F1 Ctrl+?"},
    {"Quit", "Ctrl+Q"},
    {"Tabs", nullptr},
    {"New tab", "Ctrl+T"},
    {"Open in a new tab", "Ctrl+Return"},
    {"Close the tab", "Ctrl+W"},
    {"Next, previous tab", "Ctrl+Tab Ctrl+Shift+Tab"},
    {"The same", "Ctrl+PgDown Ctrl+PgUp"},
    {"Files", nullptr},
    {"Search", "Ctrl+F"},
    {"Import files", "Ctrl+I"},
    {"Export the selected files", "Ctrl+E"},
    {"Cut, copy, paste", "Ctrl+X Ctrl+C Ctrl+V"},
    {"Select everything", "Ctrl+A"},
    {"New folder", "Ctrl+Shift+N"},
    {"Rename", "F2"},
    {"Delete", "Del"},
    {"To the folder above", "Backspace Alt+Up"},
    {"Back, forward", "Alt+Left Alt+Right"},
    {"Type the location", "F6"},
    {"Icons, details", "Ctrl+1 Ctrl+2"},
    {"Larger, smaller, usual size", "Ctrl++ Ctrl+- Ctrl+0"},
    {"Look for changes", "F5"},
    {"Menu for the selected files", "Menu Shift+F10"},
    {"Viewers", nullptr},
    {"Back to the files", "Esc"},
    {"Full screen, except for texts", "F"},
    {"Films and music", nullptr},
    {"Pause", "Space K"},
    {"Jump back, ahead", "Left Right"},
    {"Louder, quieter, silent", "Up Down M"},
    {"Previous, next", "P N"},
    {"Repeat one, all or none", "R"},
    {"Pictures", nullptr},
    {"Previous, next", "Left Right"},
    {"Closer, farther", "+ -"},
    {"Whole picture, real size", "0 1"},
    {"Turn left, right", "L R"},
    {"Save it turned like this", "Ctrl+S"},
    {"Slide show", "Space"},
    {"Delete", "Del"},
    {"PDF files", nullptr},
    {"Previous, next page", "Left Right"},
    {"First, last page", "Home End"},
    {"Scroll by a screen", "PgUp PgDown"},
    {"Closer, farther, whole width", "+ - 0"},
    {"Find", "Ctrl+F"},
    {"Next, previous match", "F3 Shift+F3"},
    {"Copy the selected text", "Ctrl+C"},
    {"Texts", nullptr},
    {"Save", "Ctrl+S"},
    {"Find", "Ctrl+F"},
    {"Next, previous match", "F3 Shift+F3"}};

/* Nothing can be chosen here, so nothing should look as if it was. */
class PlainDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
protected:
    void initStyleOption(QStyleOptionViewItem *o, const QModelIndex &i) const override
    {
        QStyledItemDelegate::initStyleOption(o, i);
        o->state &= ~(QStyle::State_HasFocus | QStyle::State_Selected);
    }
};

class Keys : public QDialog {
public:
    Keys();
};

Keys::Keys() : QDialog(win)
{
    auto *all = new QVBoxLayout(this);
    auto *tree = new QTreeWidget;
    all->setContentsMargins(20, 18, 20, 18);
    all->setSpacing(14);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    QTreeWidgetItem *section = nullptr;
    setAccessibleName("Keyboard shortcuts");
    setAttribute(Qt::WA_DeleteOnClose);
    tree->setAccessibleName("Keyboard shortcuts");
    tree->setHeaderLabels({"Action", "Shortcut"});
    tree->setUniformRowHeights(true);
    tree->setSelectionMode(QAbstractItemView::NoSelection);
    tree->setItemDelegate(new PlainDelegate(tree));
    for (const auto &s : shortcuts) {
        if (!s.keys) {
            QFont bold = tree->font();
            bold.setBold(true);
            section = new QTreeWidgetItem(tree, {s.what});
            section->setFont(0, bold);
            continue;
        }
        QStringList names;
        for (const QString &k : QString(s.keys).split(' '))
            names << QKeySequence(k, QKeySequence::PortableText)
                         .toString(QKeySequence::NativeText);
        new QTreeWidgetItem(section, {s.what, names.join("   ")});
    }
    tree->expandAll();
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->header()->setStretchLastSection(false);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
    all->addWidget(heading("Keyboard shortcuts", 1.35));
    all->addWidget(tree);
    all->addWidget(close);
    resize(76 * fontMetrics().averageCharWidth(), 40 * fontMetrics().height());
}

void keys_show()
{
    show_once<Keys>();
}
