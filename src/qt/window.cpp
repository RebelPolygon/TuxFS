/* TuxFS - the main window: tabs, the toolbar, menus and keys.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A vault can have several tabs, with folders and files. While it is locked it has one, for
 * unlocking it. */
#include "ui.h"

MainWindow *win;

/* ======================================================================== */
/* What can be done                                                          */
/* ======================================================================== */

/* These are done by the page that is shown. All keys are listed in prefs.cpp, too. */
static const struct {
    Command     what;
    const char *icon, *text, *keys;
} page_commands[] = {
    {BACK, "back", "Back", "Alt+Left Back"},
    {FORWARD, "forward", "Forward", "Alt+Right Forward"},
    {UP, "up", "To the folder above", "Alt+Up Backspace"},
    {REFRESH, "view-refresh", "Refresh", "F5 Ctrl+R"},
    {FIND, "search", "Search", "Ctrl+F"},
    {FIND_NEXT, "", "Next match", "F3"},
    {FIND_PREVIOUS, "", "Previous match", "Shift+F3"},
    {NEW_FOLDER, "folder-new", "New folder…", "Ctrl+Shift+N"},
    {NEW_FILE, "document-new", "New text file…", ""},
    {IMPORT_FILES, "document-import", "Import files…", "Ctrl+I"},
    {IMPORT_FOLDERS, "document-import", "Import folders…", ""},
    {EXPORT, "document-export", "Export…", "Ctrl+E"},
    {CUT, "edit-cut", "Cut", "Ctrl+X"},
    {COPY, "edit-copy", "Copy", "Ctrl+C"},
    {PASTE, "edit-paste", "Paste", "Ctrl+V"},
    {SELECT_ALL, "edit-select-all", "Select all", "Ctrl+A"},
    {RENAME, "edit-rename", "Rename…", "F2"},
    {REMOVE, "delete", "Delete…", "Delete"},
    {SAVE, "save", "Save", "Ctrl+S"},
    {LARGER, "zoom-in", "Larger", "Ctrl++ Ctrl+="},
    {SMALLER, "zoom-out", "Smaller", "Ctrl+-"},
    {USUAL_SIZE, "zoom-original", "Usual size", "Ctrl+0"},
    {NEW_TAB, "tab-new", "New tab", "Ctrl+T"}};

QAction *MainWindow::act(const char *sign, const QString &text, const char *how, Func func)
{
    auto *a = new QAction(text, this);
    if (*sign)
        a->setIcon(icon(sign));
    set_keys(a, how);
    connect(a, &QAction::triggered, this, std::move(func));
    addAction(a);                   /* or its keys would only work while a menu has it */
    return a;
}

QAction *MainWindow::check(const char *sign, const QString &text, const char *how, Func func)
{
    QAction *a = act(sign, text, how, std::move(func));
    a->setCheckable(true);
    return a;
}

void MainWindow::makeActions()
{
    static const char *const orders[] = {"Name", "Size", "Time of change"};
    for (const auto &c : page_commands)
        commands[c.what] = act(c.icon, c.text, c.keys, [this, what = c.what] {
            if (Page *p = current())
                p->run(what);
            showCurrent();
        });
    commands[FIND]->setCheckable(true);

    const auto view = [this](bool grid) {
        settings.grid = grid;
        settings_save();
        if (auto *f = dynamic_cast<FolderPage *>(current()))
            f->relayout();
        showCurrent();
    };
    icons = check("grid", "Icons", "Ctrl+1", [view] { view(true); });
    details = check("list", "Details", "Ctrl+2 Ctrl+3", [view] { view(false); });
    lock = act("lock", "Lock the vault", "Ctrl+L", [this] {
        if (Page *p = current(); p && p->vault)
            vault_act(p->tv, "lock");
    });
    mount = act("mount", "Mount as a folder", "", [this] {
        if (Page *p = current(); p && p->vault)
            vault_act(p->tv, "open-folder");
    });
    lock_all = act("system-lock-screen", "Lock all vaults", "Ctrl+Shift+L",
                   [] { leave_all(LEAVE_STAY); });
    create = act("add", "Create a new vault…", "Ctrl+N",
                 [] { front_form(FORM_CREATE, nullptr); });
    add_vault = act("document-open-folder", "Add an existing vault…", "Ctrl+O",
                    [] { add_existing_show(); });
    add_file = act("document-open", "Open a vault file…", "", [] { add_file_show(); });
    prefs = act("settings", "Settings…", "Ctrl+,", [] { prefs_show(); });
    keys = act("input-keyboard", "Keyboard shortcuts", "F1 Ctrl+?", [] { keys_show(); });
    about = act("help-about", "About TuxFS", "", [] { about_show(); });
    quit = act("application-exit", "Quit", "Ctrl+Q", [] { leave_all(LEAVE_QUIT); });

    show_panel = check("sidebar", "Show the vaults", "F9", [this] {
        settings.sidebar = !settings.sidebar;
        settings_save();
        arrange();
        if (settings.sidebar)
            panel->takeFocus();
        else if (Page *p = current())
            p->takeFocus();
    });
    show_menubar = check("show-menu", "Show the menu bar", "Ctrl+M", [this] {
        settings.qt_menubar = !settings.qt_menubar;
        settings_save();
        arrange();
    });
    full = check("fullscreen", "Full screen", "F11", [this] { toggleFullScreen(); });
    close_tab = act("tab-close", "Close tab", "Ctrl+W", [this] {
        if (Page *p = current())
            p->close();
    });
    const auto step = [this](int by) {
        if (tabs->count())
            tabs->setCurrentIndex((tabs->currentIndex() + tabs->count() + by) % tabs->count());
    };
    next_tab = act("go-next-view", "Next tab", "Ctrl+Tab Ctrl+PgDown", [step] { step(1); });
    previous_tab = act("go-previous-view", "Previous tab", "Ctrl+Shift+Tab Ctrl+PgUp",
                       [step] { step(-1); });
    edit_path = act("edit-rename", "Type the location", "F6", [this] { location->edit(); });
    act("", "Escape", "Escape", [this] { escape(); });

    for (int i = 0; i < 3; i++)
        sort_by[i] = check("", orders[i], "", [this, i] {
            settings.sort_key = i;
            sorted();
        });
    descending = check("", "Reversed", "", [this] {
        settings.sort_descending = !settings.sort_descending;
        sorted();
    });
    const auto shown = [this](const QString &text, bool *setting) {
        return check("", text, "", [this, setting] {
            *setting = !*setting;
            settings_save();
            if (Page *p = current())
                p->settingsChanged();
        });
    };
    folders_first = shown("Folders first", &settings.folders_first);
    thumbnails = shown("Previews of pictures and videos", &settings.thumbnails);
    show_details = shown("Size and items below the name", &settings.details);
    folder_sizes = shown("Sizes of folders", &settings.folder_sizes);
}

void MainWindow::sorted()
{
    settings_save();
    if (auto *f = dynamic_cast<FolderPage *>(current()))
        f->sort();
}

/* What they have a mark at can also be changed elsewhere. */
void MainWindow::showChecks()
{
    for (int i = 0; i < 3; i++)
        sort_by[i]->setChecked(settings.sort_key == i);
    descending->setChecked(settings.sort_descending);
    folders_first->setChecked(settings.folders_first);
    thumbnails->setChecked(settings.thumbnails);
    show_details->setChecked(settings.details);
    folder_sizes->setChecked(settings.folder_sizes);
}

/* ---- menus ----------------------------------------------------------------------------- */

void MainWindow::addVaultActions(QMenu *to, TfVault *tv)
{
    static const char *const signs[][2] = {
        {"lock", "lock"}, {"mount", "mount"}, {"open-folder", "document-open-folder"},
        {"unmount", "media-eject"}, {"check", "tools-check-spelling"},
        {"password", "dialog-password"}, {"recovery", "key"}, {"rename", "edit-rename"},
        {"repair-data", "tools-wizard"}, {"pack", "archive"}, {"unpack", "archive-extract"},
        {"forget-key", "edit-clear"}, {"show-encrypted", "folder-encrypted"},
        {"remove", "list-remove"}};
    g_autoptr(GArray) all = vault_actions(tv);
    for (guint i = 0; i < all->len; i++) {
        const VaultAction *v = &g_array_index(all, VaultAction, i);
        if (!v->name) {
            to->addSeparator();
            continue;
        }
        QAction *a = to->addAction(v->label);
        a->setCheckable(v->has_check);
        a->setChecked(v->checked);
        for (const auto &s : signs)
            if (g_str_equal(s[0], v->name))
                a->setIcon(icon(s[1]));
        connect(a, &QAction::triggered, this,
                [t = Ref<TfVault>(tv), name = v->name] { vault_act(t, name); });
    }
}

void MainWindow::makeMenus()
{
    sort_menu = new QMenu("Sort by", this);
    sort_menu->setIcon(icon("view-sort"));
    for (QAction *a : sort_by)
        sort_menu->addAction(a);
    sort_menu->addSeparator();
    sort_menu->addActions({descending, folders_first});
    connect(sort_menu, &QMenu::aboutToShow, this, [this] { showChecks(); });
    show_menu = new QMenu("Show", this);
    show_menu->setIcon(icon("view-visible"));
    show_menu->addActions({thumbnails, show_details, folder_sizes});
    connect(show_menu, &QMenu::aboutToShow, this, [this] { showChecks(); });

    vault_menu = new QMenu(this);
    vault_menu->setIcon(icon("lock"));
    connect(vault_menu, &QMenu::aboutToShow, this, [this] {
        vault_menu->clear();
        if (Page *p = current(); p && p->tv)
            addVaultActions(vault_menu, p->tv);
    });

    menu = new QMenu(this);
    for (Command c : {NEW_FOLDER, NEW_FILE, IMPORT_FILES, IMPORT_FOLDERS})
        menu->addAction(commands[c]);
    menu->addSeparator();
    for (Command c : {NEW_TAB, SELECT_ALL, REFRESH})
        menu->addAction(commands[c]);
    addViewMenus(menu);
    menu->addSeparator();
    menu->addMenu(vault_menu);
    QMenu *vaults_menu = menu->addMenu(icon("folder-encrypted"), "Vaults");
    vaults_menu->addActions({create, add_vault, add_file});
    vaults_menu->addSeparator();
    vaults_menu->addAction(lock_all);
    menu->addSeparator();
    menu->addActions({show_panel, show_menubar, full});
    menu->addSeparator();
    menu->addAction(prefs);
    QMenu *help = menu->addMenu(icon("help-contents"), "Help");
    help->addActions({keys, about});
    menu->addSeparator();
    menu->addAction(quit);
}

void MainWindow::makeMenuBar()
{
    const auto fill = [this](const QString &title, const QList<int> &what) {
        QMenu *m = menuBar()->addMenu(title);
        for (int c : what)
            if (c < 0)
                m->addSeparator();
            else
                m->addAction(commands[c]);
        return m;
    };
    QMenu *m = fill("&File", {NEW_TAB, NEW_FOLDER, NEW_FILE, -1, IMPORT_FILES, IMPORT_FOLDERS,
                              EXPORT, SAVE, -1});
    m->addActions({close_tab, quit});
    fill("&Edit", {CUT, COPY, PASTE, -1, RENAME, REMOVE, -1, SELECT_ALL, FIND, FIND_NEXT,
                   FIND_PREVIOUS});
    m = fill("&View", {});
    m->addActions({icons, details});
    addViewMenus(m);
    m->addSeparator();
    m->addActions({commands[LARGER], commands[SMALLER], commands[USUAL_SIZE],
                   commands[REFRESH]});
    m->addSeparator();
    m->addActions({show_panel, full});
    m = fill("&Go", {BACK, FORWARD, UP, -1});
    m->addActions({edit_path, next_tab, previous_tab});
    m = fill("V&aults", {});
    m->addMenu(vault_menu);
    m->addSeparator();
    m->addActions({create, add_vault, add_file});
    m->addSeparator();
    m->addAction(lock_all);
    fill("&Settings", {})->addActions({show_menubar, prefs});
    fill("&Help", {})->addActions({keys, about});
}

void MainWindow::showAddMenu(QWidget *at)
{
    auto *m = new QMenu(this);
    m->setAttribute(Qt::WA_DeleteOnClose);
    m->addActions({create, add_vault, add_file});
    m->popup(at->mapToGlobal(QPoint(0, at->height())));
}

/* ---- the toolbar ----------------------------------------------------------------------- */

void MainWindow::makeToolbar()
{
    toolbar = new Bar(8, 0);
    toolbar->setWindowTitle("Toolbar");
    addToolBar(toolbar);
    toolbar->setMovable(false);
    toolbar->toggleViewAction()->setVisible(false);
    location = new LocationBar;
    spacer = new QWidget;
    /* Not as the menu of a button: until that is closed, the button waits for it. */
    main_menu = act("menu", "Menu", "F10", [this] {
        const QWidget *b = toolbar->widgetForAction(main_menu);
        const int x = isRightToLeft() ? 0 : b->width() - menu->sizeHint().width();
        menu->popup(b->mapToGlobal(QPoint(x, b->height())));
    });
    /* What one comes for: putting something in. */
    add_button = new QToolButton;
    add_button->setText("Add");
    add_button->setIcon(icon("add"));
    add_button->setToolTip("Add files or folders to this vault");
    add_button->setAccessibleName("Add files");
    add_button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    add_button->setPopupMode(QToolButton::InstantPopup);
    auto *add_menu = new QMenu(add_button);
    add_menu->addActions({commands[IMPORT_FILES], commands[IMPORT_FOLDERS]});
    add_menu->addSeparator();
    add_menu->addActions({commands[NEW_FOLDER], commands[NEW_FILE]});
    add_button->setMenu(add_menu);

    toolbar->addActions({commands[BACK], commands[FORWARD], icons, details});
    toolbar->addWidget(spacer);
    toolbar->addWidget(location);
    auto *gap = new QWidget;
    gap->setFixedWidth(6);
    toolbar->addWidget(gap);
    toolbar->addWidget(add_button);
    add_button->setAutoRaise(false);
    toolbar->addActions({commands[FIND], mount, lock, main_menu});
    toolbar->finish();
}

/* It begins where the files do, unless the buttons before it need more space. */
void MainWindow::alignLocation()
{
    const int files = panel->isVisible() ? panel->width() + splitter->handleWidth() : 0;
    const int before = isRightToLeft() ? toolbar->width() - spacer->geometry().right() - 1
                                       : spacer->x();
    spacer->setFixedWidth(qMax(0, files - before));
}

/* ======================================================================== */
/* Tabs                                                                      */
/* ======================================================================== */

QList<Page *> MainWindow::pages(TfVault *tv) const
{
    QList<Page *> found;
    for (int i = 0; i < tabs->count(); i++)
        if (!tv || page(i)->tv == tv)
            found << page(i);
    return found;
}

Page *MainWindow::viewerOf(TfVault *tv, const char *path, FileKind kind) const
{
    for (Page *p : pages(tv))
        if (auto *v = dynamic_cast<Viewer *>(p); v && v->path == path && v->file_kind == kind)
            return v;
    return nullptr;
}

void MainWindow::insert(Page *p, int at)
{
    tabs->insertTab(at, p, p->icon(), literal(p->title()));
    changed(p);
}

void MainWindow::add(Page *p, Page *after, bool behind)
{
    const int at = after ? tabs->indexOf(after) : tabs->currentIndex();
    insert(p, at + 1);
    if (!behind)
        bring(p);
}

void MainWindow::openTab(TfVault *tv, const char *dir, bool behind)
{
    const QList<Page *> have = pages(tv);
    if (tv->vault)
        add(new FolderPage(tv, dir), nullptr, behind);
    else if (have.isEmpty())
        add(locked_page(tv), nullptr, false);
    else                            /* one form for unlocking is enough */
        bring(have[0]);
}

/* The one shown last, if it has several. A form for unlocking gives way to another one, as
 * otherwise going through the list would leave a trail of them. */
void MainWindow::select(TfVault *tv)
{
    Page *last = nullptr, *form = nullptr;
    for (Page *p : pages(nullptr)) {
        if (p->tv == tv && (!last || p->used > last->used))
            last = p;
        if (!p->tv || (p->kind == Page::Locked && !p->tv->busy))
            form = p;
    }
    if (!last && form) {
        last = tv->vault ? new FolderPage(tv, "/") : locked_page(tv);
        replace(form, last);
    } else if (!last) {
        openTab(tv, "/", false);
        return;
    }
    bring(last);
    if (!panel->hasKeyboard())
        last->takeFocus();
}

void MainWindow::replace(Page *old, Page *now)
{
    const int i = tabs->indexOf(old);
    if (i < 0) {                    /* it is on its way out already */
        dispose(now);
        return;
    }
    const bool shown = tabs->currentIndex() == i;
    setUpdatesEnabled(false);
    insert(now, i);
    if (shown)
        bring(now);
    tabs->removeTab(tabs->indexOf(old));
    setUpdatesEnabled(true);
    Dialog::dismiss(old);
    dispose(old);
    something_to_lose();
}

/* The folder stays as it is meanwhile, so nothing has to be read or drawn anew when it comes
 * back. */
void MainWindow::cover(FolderPage *files, Viewer *v)
{
    const int i = tabs->indexOf(files);
    if (i < 0) {                    /* another file covers it by now */
        dispose(v);
        return;
    }
    v->under = files;
    setUpdatesEnabled(false);
    insert(v, i);
    if (tabs->currentWidget() == files)
        bring(v);
    tabs->removeTab(tabs->indexOf(files));
    setUpdatesEnabled(true);
}

void MainWindow::remove(Page *p)
{
    Dialog::dismiss(p);             /* which can lead here, too */
    const int i = tabs->indexOf(p);
    if (i < 0)
        return;
    if (tabs->count() == 1) {       /* there is always one */
        g_autoptr(TfVault) first = TF_VAULT(g_list_model_get_item(vaults(), 0));
        replace(p, !first ? welcome_page() : first->vault ? new FolderPage(first, "/")
                                                          : locked_page(first));
        return;
    }
    tabs->removeTab(i);
    dispose(p);
    something_to_lose();
}

/* Of several tabs of a vault that was locked, only one stays, for unlocking it again. */
void MainWindow::follow(TfVault *tv)
{
    const QList<Page *> all = pages(tv);
    Page *stays = current() && current()->tv == tv ? current() : all.value(0);
    for (Page *p : all) {
        const bool form = p->kind == Page::Locked;
        if (form ? !tv->vault : p->vault == tv->vault)
            changed(p);
        else if (tv->vault)
            replace(p, new FolderPage(tv, "/"));
        else if (p == stays)
            replace(p, locked_page(tv));
        else
            remove(p);
    }
}

void MainWindow::vaultsChanged()
{
    for (Page *p : pages(nullptr))
        if (p->tv && !g_list_store_find(G_LIST_STORE(vaults()), p->tv, nullptr))
            remove(p);
}

void MainWindow::changed(Page *p)
{
    const int i = tabs->indexOf(p);
    if (i < 0)
        return;
    const QString title = p->title();
    if (tabs->tabText(i) != literal(title))
        tabs->setTabText(i, literal(title));
    tabs->setTabIcon(i, p->icon());
    tabs->setTabToolTip(i, p->path.isEmpty() || !p->tv ? title
                               : QString::fromUtf8(p->tv->name) + take(display_name(p->path)));
    if (i == tabs->currentIndex())
        showCurrent();
}

void MainWindow::tabChanged()
{
    static quint64 now;
    Page *p = current();
    if (!p)
        return;
    p->used = ++now;
    arrange();
    showCurrent();
    p->fullScreenChanged(is_full);
    if (!panel->hasKeyboard())
        p->takeFocus();
}

void MainWindow::showCurrent()
{
    Page *p = current();
    if (!p)
        return;
    const bool files = p->kind == Page::Files, viewer = p->kind == Page::File;
    for (int c = 0; c < N_COMMANDS; c++)
        commands[c]->setEnabled(p->can(Command(c)));
    commands[BACK]->setText(viewer ? "Back to the files" : "Back");
    set_keys(commands[BACK], page_commands[BACK].keys);
    commands[FIND]->setChecked(p->searching());
    icons->setEnabled(files);
    details->setEnabled(files);
    icons->setChecked(files && settings.grid);
    details->setChecked(files && !settings.grid);
    add_button->setEnabled(p->can(IMPORT_FILES));
    mount->setVisible(settings.allow_mount);
    mount->setEnabled(p->vault);
    mount->setText(p->tv && p->tv->mount ? "Open the mounted folder" : "Mount as a folder");
    mount->setToolTip(mount->text());
    lock->setEnabled(p->vault);
    lock_all->setEnabled(vaults_open_count());
    vault_menu->setTitle(p->tv ? literal(QStringLiteral("“%1”").arg(p->tv->name))
                               : QStringLiteral("This vault"));
    vault_menu->setEnabled(p->tv);
    location->show(p);
    panel->show(p->tv);
}

void MainWindow::tabMenu(const QPoint &at)
{
    const QPointer<Page> p = page(tabs->tabBar()->tabAt(at));
    auto *m = new QMenu(this);
    const auto item = [this, m](const char *sign, const QString &text, Func func) {
        connect(m->addAction(icon(sign), text), &QAction::triggered, this, std::move(func));
    };
    m->setAttribute(Qt::WA_DeleteOnClose);
    if (!p)
        m->addAction(commands[NEW_TAB]);
    if (p && p->can(NEW_TAB))
        item("tab-new", "New tab", [p] { if (p) p->run(NEW_TAB); });
    if (p && tabs->count() > 1)
        item("tab-close-other", "Close the other tabs", [this, p] {
            for (Page *other : pages(nullptr))
                if (p && other != p)
                    other->close();
        });
    if (p)
        item("tab-close", "Close tab", [p] { if (p) p->close(); });
    m->popup(tabs->tabBar()->mapToGlobal(at));
}

/* ======================================================================== */
/* The window itself                                                         */
/* ======================================================================== */

void MainWindow::toast(const QString &text)
{
    const QWidget *in = bubble->parentWidget();
    const int most = qMin(in->width() - 40, 64 * fontMetrics().averageCharWidth());
    bubble->setText(text);
    bubble->setFixedWidth(qMin(most, fontMetrics().horizontalAdvance(text) + 48));
    bubble->adjustSize();
    bubble->move((in->width() - bubble->width()) / 2, in->height() - bubble->height() - 48);
    bubble->show();
    bubble->raise();
    bubble_timer.start(3000 + 40 * int(text.size()));
    QAccessibleEvent told(bubble, QAccessible::Alert);
    QAccessible::updateAccessibility(&told);
}

void MainWindow::openedByMouse()
{
    opened.start();
    opened_at = QCursor::pos();
}

void MainWindow::toggleFullScreen()
{
    full_ours = !isFullScreen();
    setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void MainWindow::endFullScreen()
{
    if (full_ours && isFullScreen())
        toggleFullScreen();
}

/* Full screen first, then whatever is open in the page, and then the page. */
void MainWindow::escape()
{
    Page *p = current();
    if (location->stopEditing())
        p->takeFocus();
    else if (isFullScreen())
        toggleFullScreen();
    else if (p && !p->escape() && p->kind == Page::File)
        p->run(BACK);
    showCurrent();
}

/* A viewer has the full screen to itself. */
void MainWindow::arrange()
{
    const Page *p = current();
    const bool bare = is_full && p && p->kind == Page::File;
    const bool list = settings.sidebar && !bare;
    toolbar->setVisible(!bare);
    panel->setVisible(list);
    menuBar()->setVisible(settings.qt_menubar && !bare);
    main_menu->setVisible(!settings.qt_menubar);
    tabs->tabBar()->setVisible(!bare && tabs->count() > 1);
    QWidget *place = list || bare ? (QWidget *)panel : below;
    if (panel->activities->parentWidget() != place)
        place->layout()->addWidget(panel->activities);
    below->setVisible(place == below);
    show_panel->setChecked(settings.sidebar);
    show_menubar->setChecked(settings.qt_menubar);
    full->setChecked(is_full);
    /* The toolbar has to be laid out first. */
    QTimer::singleShot(0, this, [this] { alignLocation(); });
}

/* Whenever it goes away. */
void MainWindow::saveSize()
{
    if (!isVisible())
        return;
    settings.maximized = isMaximized();
    if (!settings.maximized && !isFullScreen()) {
        settings.width = width();
        settings.height = height();
    }
    settings_save();
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    e->ignore();                    /* it goes away when all is settled */
    /* Not from in here: Qt is still busy with the window that this may hide. */
    QTimer::singleShot(0, this, [] { leave_window(); });
}

void MainWindow::changeEvent(QEvent *e)
{
    QMainWindow::changeEvent(e);
    if (e->type() != QEvent::WindowStateChange || is_full == isFullScreen())
        return;
    is_full = isFullScreen();
    arrange();
    if (Page *p = current())
        p->fullScreenChanged(is_full);
}

void MainWindow::resizeEvent(QResizeEvent *e)
{
    QMainWindow::resizeEvent(e);
    bubble->hide();
    QTimer::singleShot(0, this, [this] { alignLocation(); });
}

/* For all of the program. */
bool MainWindow::eventFilter(QObject *o, QEvent *e)
{
    if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonDblClick) {
        const QPoint at = static_cast<QMouseEvent *>(e)->globalPosition().toPoint();
        const bool again = opened.isValid() &&
                           opened.elapsed() < QApplication::doubleClickInterval() &&
                           (at - opened_at).manhattanLength() < 8;
        if (again || !o->isWindowType())
            swallowing = again;
        if (again)
            return true;
    } else if (e->type() == QEvent::MouseButtonRelease && swallowing) {
        return true;
    }
    switch (e->type()) {
    case QEvent::KeyPress:
        switch (static_cast<QKeyEvent *>(e)->key()) {
        case Qt::Key_Tab: case Qt::Key_Backtab: case Qt::Key_Up: case Qt::Key_Down:
        case Qt::Key_Left: case Qt::Key_Right: case Qt::Key_Home: case Qt::Key_End:
        case Qt::Key_PageUp: case Qt::Key_PageDown:
            set_by_keyboard(true);
        }
        guard_input();
        break;
    case QEvent::MouseButtonPress:
    case QEvent::TouchBegin:
        set_by_keyboard(false);
        guard_input();
        break;
    case QEvent::Wheel:
        guard_input();
        break;
    case QEvent::MouseMove:
        guard_activity();
        break;
    case QEvent::MouseButtonRelease: {
        const auto *m = static_cast<QMouseEvent *>(e);
        if (o != tabs->tabBar() || m->button() != Qt::MiddleButton)
            break;
        if (Page *p = page(tabs->tabBar()->tabAt(m->position().toPoint())))
            p->close();
        return true;
    }
    default:
        break;
    }
    return false;
}

/* Its handle is a line, in any style. */
class ThinHandle : public QSplitterHandle {
public:
    using QSplitterHandle::QSplitterHandle;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter(this).fillRect(rect(), line_colour(palette()));
    }
};

class ThinSplitter : public QSplitter {
protected:
    QSplitterHandle *createHandle() override { return new ThinHandle(orientation(), this); }
};

MainWindow::MainWindow()
    : tabs(new QTabWidget), splitter(new ThinSplitter), below(new QWidget), bubble(new QLabel)
{
    win = this;
    setWindowTitle("TuxFS");
    setContextMenuPolicy(Qt::NoContextMenu);
    makeActions();
    makeMenus();
    makeMenuBar();
    makeToolbar();
    panel = new VaultPanel;

    tabs->setDocumentMode(true);
    tabs->setTabsClosable(true);
    tabs->setMovable(true);
    tabs->setTabBarAutoHide(true);
    tabs->setElideMode(Qt::ElideMiddle);
    tabs->tabBar()->setExpanding(false);
    tabs->tabBar()->setSelectionBehaviorOnRemove(QTabBar::SelectPreviousTab);
    tabs->tabBar()->setAcceptDrops(true);
    tabs->tabBar()->setChangeCurrentOnDrag(true);   /* to drop files in another one */
    tabs->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabs, &QTabWidget::currentChanged, this, [this] { tabChanged(); });
    connect(tabs, &QTabWidget::tabCloseRequested, this, [this](int i) { page(i)->close(); });
    connect(tabs, &QTabWidget::tabBarDoubleClicked, this, [this](int i) {
        if (Page *p = current(); i < 0 && p && p->can(NEW_TAB))
            p->run(NEW_TAB);
    });
    connect(tabs->tabBar(), &QWidget::customContextMenuRequested, this,
            [this](const QPoint &at) { tabMenu(at); });

    auto *right = new QWidget;
    auto *column = new QVBoxLayout(right), *down = new QVBoxLayout(below);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    column->addWidget(tabs, 1);
    column->addWidget(below);
    down->setContentsMargins(0, 0, 0, 0);
    splitter->addWidget(panel);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 1);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(1);
    const int list = settings.qt_list_width ? settings.qt_list_width
                                            : panel->sizeHint().width();
    splitter->setSizes({list, settings.width - list});
    connect(splitter, &QSplitter::splitterMoved, this, [this] {
        settings.qt_list_width = panel->width();
        alignLocation();
    });
    auto *centre = new QWidget;
    auto *rows = new QVBoxLayout(centre);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(0);
    if (style()->name() != "breeze")            /* it draws one itself */
        rows->addWidget(new Line(Qt::Horizontal));
    rows->addWidget(splitter, 1);
    setCentralWidget(centre);

    bubble->setParent(right);
    bubble->setObjectName("toast");
    bubble->setWordWrap(true);
    bubble->setAlignment(Qt::AlignCenter);
    bubble->setTextFormat(Qt::PlainText);
    bubble->setAttribute(Qt::WA_TransparentForMouseEvents);
    bubble->setStyleSheet("#toast { background: palette(tool-tip-base); padding: 10px 14px;"
                          " color: palette(tool-tip-text); border-radius: 8px;"
                          " border: 1px solid palette(mid); }");
    bubble->hide();
    bubble_timer.setSingleShot(true);
    connect(&bubble_timer, &QTimer::timeout, bubble, &QWidget::hide);

    insert(welcome_page(), 0);
    resize(settings.width, settings.height);
    if (settings.maximized)
        setWindowState(Qt::WindowMaximized);
    arrange();
    on_signal(vaults(), "items-changed", this, [this] { vaultsChanged(); });
    qApp->installEventFilter(this);
}
