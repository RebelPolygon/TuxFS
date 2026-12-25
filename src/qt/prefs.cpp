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
private:
    QVBoxLayout *addPage(const char *icon, const char *themed, const QString &title);
    QCheckBox *addCheck(QVBoxLayout *to, const QString &title, const QString &text,
                        bool *setting);
    void addIdle(QVBoxLayout *to);
    void addMountDir(QVBoxLayout *to);
    void addAutostart(QVBoxLayout *to);
    void showMountDir();
    void changed() { buttons->button(QDialogButtonBox::Apply)->setEnabled(true); }
    void apply();
    QListWidget      *list;
    QStackedWidget   *pages;
    QDialogButtonBox *buttons;
    QList<std::pair<QCheckBox *, bool *>> checks;
    QComboBox        *idle;
    QCheckBox        *autostart = nullptr;
    QLabel           *mount_place;
    QByteArray        mount_dir = settings.mount_dir;
};

static const int idle_minutes[] = {0, 1, 2, 5, 10, 15, 30, 60, 120, 240};

/* An icon, and the title below it. */
class PageDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    enum { ICON = 32, PAD = 8 };
    QSize sizeHint(const QStyleOptionViewItem &o, const QModelIndex &) const override
    {
        return QSize(100, ICON + 2 * o.fontMetrics.height() + 3 * PAD);
    }
    void paint(QPainter *p, const QStyleOptionViewItem &given,
               const QModelIndex &i) const override
    {
        const auto *view = static_cast<const QWidget *>(parent());
        QStyleOptionViewItem o = given;
        use_colours(&o);
        const bool chosen = o.state & QStyle::State_Selected;
        const QRect r = o.rect.adjusted(PAD, PAD, -PAD, -PAD);
        const QRect sign(r.center().x() - ICON / 2, r.y(), ICON, ICON);
        o.showDecorationSelected = true;
        view->style()->drawPrimitive(QStyle::PE_PanelItemViewItem, &o, p, view);
        qvariant_cast<QIcon>(i.data(Qt::DecorationRole))
            .paint(p, sign, Qt::AlignCenter, icon_mode(o.palette, chosen));
        p->setPen(o.palette.color(chosen ? QPalette::HighlightedText : QPalette::Text));
        p->drawText(r.adjusted(0, ICON + PAD / 2, 0, PAD),
                    Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, i.data().toString());
    }
};

QVBoxLayout *Prefs::addPage(const char *own, const char *themed, const QString &title)
{
    auto *scroll = new QScrollArea;
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    new QListWidgetItem(QIcon::fromTheme(themed, icon(own)), title, list);
    column->addWidget(heading(title, 1.35));
    column->addSpacing(6);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(page);
    pages->addWidget(scroll);
    return column;
}

/* What it is about is told right below it. */
static void add_with(QVBoxLayout *to, QWidget *what, QLayout *row, const QString &text)
{
    const QStyle *s = what->style();
    auto *both = new QVBoxLayout;
    both->setSpacing(1);
    if (row)
        both->addLayout(row);
    else
        both->addWidget(what);
    if (!text.isEmpty()) {
        QLabel *about = small_label(text);
        if (!row)
            about->setContentsMargins(s->pixelMetric(QStyle::PM_IndicatorWidth) +
                                          s->pixelMetric(QStyle::PM_CheckBoxLabelSpacing), 0,
                                      0, 0);
        what->setAccessibleDescription(text);
        both->addWidget(about);
    }
    to->addLayout(both);
    to->addSpacing(5);
}

QCheckBox *Prefs::addCheck(QVBoxLayout *to, const QString &title, const QString &text,
                           bool *setting)
{
    auto *box = new QCheckBox(title);
    if (setting) {
        box->setChecked(*setting);
        checks << std::pair(box, setting);
    }
    connect(box, &QCheckBox::toggled, this, [this] { changed(); });
    add_with(to, box, nullptr, text);
    return box;
}

void Prefs::addIdle(QVBoxLayout *to)
{
    auto *row = new QHBoxLayout;
    auto *title = new QLabel("Lock vaults that are not used");
    idle = new QComboBox;
    idle->addItems({"Never", "1 minute", "2 minutes", "5 minutes", "10 minutes", "15 minutes",
                    "30 minutes", "1 hour", "2 hours", "4 hours"});
    for (int i = 0; i < int(G_N_ELEMENTS(idle_minutes)); i++)
        if (settings.idle_minutes >= idle_minutes[i])
            idle->setCurrentIndex(i);
    title->setBuddy(idle);
    row->setSpacing(8);
    connect(idle, &QComboBox::currentIndexChanged, this, [this] { changed(); });
    row->addWidget(title);
    row->addWidget(idle);
    row->addStretch();
    add_with(to, idle, row, "Counts from the last click, key or access to a file.");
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

void Prefs::addMountDir(QVBoxLayout *to)
{
    auto *row = new QHBoxLayout;
    auto *change = new QPushButton(QIcon::fromTheme("document-open-folder"), "Change…");
    mount_place = small_label();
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
    row->addWidget(mount_place, 1);
    row->addWidget(change);
    to->addLayout(row);
    to->addSpacing(6);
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
             &settings.keep_in_background);
    addAutostart(p);
    p->addStretch();

    p = addPage("unlock", "preferences-security", "What may leave the app");
    addCheck(p, "Mounting vaults as folders",
             "While mounted, every program you run can read the files.", &settings.allow_mount);
    addCheck(p, "Remove traces of mounted vaults",
             "Preview pictures and lists of recently used files that other programs make of "
             "them.", &settings.remove_traces);
    addCheck(p, "Opening files with other programs", {}, &settings.allow_open_with);
    addCheck(p, "Exporting files", {}, &settings.allow_export);
    addCheck(p, "Saving keys in the keyring",
             "Whoever can unlock your desktop session can then open the vault.",
             &settings.allow_saved_keys);
    p->addStretch();

    p = addPage("settings", "preferences-other", "Other");
    addMountDir(p);
    addCheck(p, "Offer to wipe imported originals",
             "Asks after each import whether the unencrypted files should go.",
             &settings.offer_wipe);
    p->addStretch();

    auto *all = new QHBoxLayout(this);
    auto *right = new QVBoxLayout, *below = new QVBoxLayout;
    auto *edge = new QFrame, *line = new QFrame;
    const auto margin = [this](QStyle::PixelMetric m) { return style()->pixelMetric(m); };
    edge->setFrameStyle(int(QFrame::VLine) | int(QFrame::Sunken));
    line->setFrameStyle(int(QFrame::HLine) | int(QFrame::Sunken));
    list->setAccessibleName("Pages");
    list->setItemDelegate(new PageDelegate(list));
    list->setFrameShape(QFrame::NoFrame);
    list->setFixedWidth(21 * fontMetrics().averageCharWidth());
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(list, &QListWidget::currentRowChanged, pages, &QStackedWidget::setCurrentIndex);
    list->setCurrentRow(0);
    all->setContentsMargins(0, 0, 0, 0);
    all->setSpacing(0);
    all->addWidget(list);
    all->addWidget(edge);
    all->addLayout(right, 1);
    right->setSpacing(0);
    right->addWidget(pages, 1);
    right->addWidget(line);
    right->addLayout(below);
    below->setContentsMargins(margin(QStyle::PM_LayoutLeftMargin),
                              margin(QStyle::PM_LayoutTopMargin),
                              margin(QStyle::PM_LayoutRightMargin),
                              margin(QStyle::PM_LayoutBottomMargin));
    below->addWidget(buttons);
    buttons->button(QDialogButtonBox::Apply)->setEnabled(false);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        apply();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this,
            [this] { apply(); });
    resize(92 * fontMetrics().averageCharWidth(), 32 * fontMetrics().height());
}

void Prefs::apply()
{
    g_autoptr(GError) e = nullptr;
    for (const auto &[box, setting] : std::as_const(checks))
        *setting = box->isChecked();
    settings.idle_minutes = idle_minutes[idle->currentIndex()];
    g_free(settings.mount_dir);
    settings.mount_dir = g_strdup(mount_dir);
    settings_save();
    if (autostart && autostart->isChecked() != autostart_get() &&
        !autostart_set(autostart->isChecked(), &e)) {
        toast("That did not work: %s", e->message);
        autostart->setChecked(autostart_get());
    }
    /* Menus and buttons depend on some of these. */
    for (guint i = 0; i < g_list_model_get_n_items(vaults()); i++) {
        g_autoptr(TfVault) tv = TF_VAULT(g_list_model_get_item(vaults(), i));
        tf_vault_changed(tv);
    }
    for (Page *p : win->pages(nullptr))
        p->settingsChanged();
    win->showCurrent();
    buttons->button(QDialogButtonBox::Apply)->setEnabled(false);
}

/* Shows a window of which there is only one. */
template <typename T> static void show_once()
{
    static QPointer<T> open;
    if (!open)
        open = new T;
    open->show();
    open->raise();
    open->activateWindow();
}

void prefs_show()
{
    show_once<Prefs>();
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
    grid->setContentsMargins(0, 6, 0, 0);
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

class Keys : public QDialog {
public:
    Keys();
};

Keys::Keys() : QDialog(win)
{
    auto *all = new QVBoxLayout(this);
    auto *tree = new QTreeWidget;
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    QTreeWidgetItem *section = nullptr;
    setAccessibleName("Keyboard shortcuts");
    setAttribute(Qt::WA_DeleteOnClose);
    tree->setAccessibleName("Keyboard shortcuts");
    tree->setHeaderLabels({"Action", "Shortcut"});
    tree->setUniformRowHeights(true);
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
