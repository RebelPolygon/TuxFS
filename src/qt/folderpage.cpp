/* TuxFS - a tab with a folder of an open vault.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * What is in the folder comes from app/folder.c. */
#include "fileview.h"

/* ======================================================================== */
/* Putting it together                                                       */
/* ======================================================================== */

static bool can_paste;              /* something on the clipboard is of use here */

static void clipboard_changed()
{
    const QMimeData *m = QGuiApplication::clipboard()->mimeData();
    if (!parcel_in(m))
        clip_set(nullptr);
    can_paste = parcel_in(m) || (m && m->hasUrls());
    win->showCurrent();
}

static void watch_clipboard()
{
    static bool watched;
    if (watched)
        return;
    watched = true;
    QObject::connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, win,
                     clipboard_changed);
    QTimer::singleShot(0, win, clipboard_changed);
}

FolderPage::FolderPage(TfVault *v, const char *dir, const char *select)
    : Page(Files, v, dir), notes(new QWidget), search_bar(new QWidget), status_bar(new QWidget),
      note(new QWidget)
{
    static const FolderFuncs funcs = {
        [](gpointer p) { ((FolderPage *)p)->stateChanged(); },
        [](const char *file, bool elsewhere, gpointer p) {
            ((FolderPage *)p)->arrived(file, elsewhere);
        },
        [](gpointer p) { ((FolderPage *)p)->sort(); },
        [](TfFile *f, gpointer p) {
            if (((FolderPage *)p)->isVisible())
                ((FolderPage *)p)->open(f, FILE_TEXT);
        },
        [](gpointer p) {
            if (((FolderPage *)p)->entered && ((FolderPage *)p)->isVisible())
                ((FolderPage *)p)->toMatches(true);
        },
        [](gpointer p) {
            return ((FolderPage *)p)->isVisible() && ((FolderPage *)p)->isActiveWindow();
        }};
    watch_clipboard();
    folder = folder_new(v, &funcs, this);
    model = new FileModel(folder_files(folder));
    model->setParent(this);
    view = new FileView(this, model);
    makeSearchBar();
    makeStatusBar();
    auto *all = new QVBoxLayout(this), *in_notes = new QVBoxLayout(notes);
    in_notes->setContentsMargins(12, 10, 12, 6);
    in_notes->setSpacing(6);
    notes->hide();
    all->setContentsMargins(0, 0, 0, 0);
    all->setSpacing(0);
    for (QWidget *w : {search_bar, notes})
        all->addWidget(w);
    all->addWidget(view, 1);
    all->addWidget(new Line(Qt::Horizontal));
    all->addWidget(status_bar);

    /* In place of the files, if there are none. */
    auto *lines = new QVBoxLayout(note);
    note->setParent(this);
    note->setAttribute(Qt::WA_TransparentForMouseEvents);
    note_icon = new QLabel;
    note_title = heading({}, 1.25);
    note_text = text_label({}, true);
    spinner = new Spinner(32, this);
    spinner->hide();
    lines->addStretch(2);
    for (QLabel *l : {note_icon, note_title, note_text}) {
        l->setAlignment(Qt::AlignCenter);
        lines->addWidget(l);
    }
    lines->addStretch(3);
    note->hide();
    view->installEventFilter(this);

    on_signal(v, "changed", this, [this] { showNotes(); });
    showNotes();
    folder_show(folder, dir, select);
}

FolderPage::~FolderPage()
{
    delete view;                    /* it still shows files of the model */
    delete model;
    folder_free(folder);
}

void FolderPage::makeSearchBar()
{
    auto *row = new QHBoxLayout(search_bar);
    auto *regex = new QToolButton, *shut = new QToolButton;
    field = new QLineEdit;
    field->setPlaceholderText("Search this folder and below");
    field->setAccessibleName("Search this folder and below");
    field->setClearButtonEnabled(true);
    field->installEventFilter(this);
    regex->setText(".*");
    regex->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    regex->setCheckable(true);
    regex->setChecked(settings.search_regex);
    regex->setAutoRaise(true);
    regex->setAccessibleName("Regular expression");
    regex->setToolTip("Regular expression");
    shut->setIcon(::icon("close"));
    shut->setAutoRaise(true);
    shut->setAccessibleName("Close");
    shut->setToolTip("Close");
    row->setContentsMargins(12, 8, 12, 8);
    row->setSpacing(6);
    row->addWidget(field, 1);
    row->addWidget(regex);
    row->addWidget(shut);
    search_bar->hide();
    keys_for_buttons(search_bar);

    typed.setSingleShot(true);
    typed.setInterval(200);
    connect(&typed, &QTimer::timeout, this, [this] { searchStart(); });
    connect(field, &QLineEdit::textChanged, this, [this] {
        entered = false;
        typed.start();
    });
    connect(field, &QLineEdit::returnPressed, this, [this] {
        if (field->text().isEmpty())
            return;
        if (typed.isActive())
            searchStart();
        if (folder_busy(folder))
            entered = true;
        else if (folder_query(folder))
            toMatches(true);
    });
    connect(regex, &QToolButton::toggled, this, [this](bool on) {
        settings.search_regex = on;
        settings_save();
        searchStart();
    });
    connect(shut, &QToolButton::clicked, this, [this] { searchClose(); });
}

void FolderPage::makeStatusBar()
{
    auto *row = new QHBoxLayout(status_bar);
    status = text_label();
    space = text_label({}, true);
    size = new QSlider(Qt::Horizontal);
    size->setRange(0, 12);
    size->setPageStep(1);
    size->setValue(settings.qt_zoom);
    size->setFixedWidth(16 * fontMetrics().averageCharWidth());
    size->setFocusPolicy(Qt::TabFocus);
    size->setAccessibleName("Size of the icons");
    size->setToolTip("Size of the icons");
    connect(size, &QSlider::valueChanged, this, [this](int to) { zoom(to); });
    status->setWordWrap(false);
    space->setWordWrap(false);
    row->setContentsMargins(16, 6, 16, 6);
    row->setSpacing(18);
    row->addWidget(status, 1);
    if (vault_read_only(vault))
        row->addWidget(text_label("read-only", true));
    row->addWidget(size);
    row->addWidget(space);
    status->setMinimumWidth(0);
    status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
}

QString FolderPage::title() const
{
    return path == "/" ? Page::title() : name_of(path);
}

QIcon FolderPage::icon() const
{
    return path == "/" ? Page::icon() : ::icon("folder");
}

/* ======================================================================== */
/* What the folder shows                                                     */
/* ======================================================================== */

void FolderPage::stateChanged()
{
    const char *title, *text;
    const FolderState state = folder_state(folder, &title, &text);
    const bool nothing = state != FOLDER_FILES && state != FOLDER_LOADING;
    if (nothing) {
        const QIcon sign = ::icon(state == FOLDER_EMPTY       ? "folder"
                                  : state == FOLDER_NOT_FOUND ? "search" : "warning");
        note_icon->setPixmap(sign.pixmap(QSize(64, 64), devicePixelRatioF(), QIcon::Disabled));
        note_title->setText(title);
        note_text->setText(text);
        placeNote();
    }
    note->setVisible(nothing);
    spinner->setVisible(state == FOLDER_LOADING);
    space->setText(folder_space(folder));
    showStatus();
    if (win->current() == this)
        win->showCurrent();
}

void FolderPage::placeNote()
{
    const QRect r = view->viewport()->geometry().translated(view->pos());
    note->setGeometry(r);
    spinner->move(r.center() - spinner->rect().center());
}

void FolderPage::arrived(const char *select_path, bool elsewhere)
{
    const bool typing = std::exchange(emptied, false);
    path = folder_dir(folder);
    if (elsewhere) {
        view->setWide(false);
        if (!typing)
            searchForget();
        win->changed(this);
    }
    if (!select(select_path) && elsewhere && !typing)
        view->toStart();
    else if (!elsewhere || typing)
        return;
    /* Or the keyboard would be left with something that is gone. */
    if (isVisible() && !win->listHasKeyboard())
        view->setFocus();
}

void FolderPage::showStatus()
{
    g_autoptr(GPtrArray) files = selected();
    status->setText(take(folder_status(folder, files)));
}

void FolderPage::showNotes()
{
    g_autoptr(GPtrArray) now = vault_notes(tv);
    QString all;
    for (guint i = 0; i < now->len; i++)
        all += QString::fromUtf8(((VaultNote *)now->pdata[i])->text) + '\n';
    if (all == notes_shown)
        return;                     /* so that nobody loses a button under the pointer */
    notes_shown = all;
    while (QLayoutItem *i = notes->layout()->takeAt(0)) {
        i->widget()->hide();
        i->widget()->deleteLater();
        delete i;
    }
    for (guint i = 0; i < now->len; i++) {
        const auto *n = (const VaultNote *)now->pdata[i];
        auto *bar = new MessageBar(n->kind == NOTE_MOUNTED   ? MessageBar::Good
                                   : n->kind == NOTE_DAMAGED ? MessageBar::Bad
                                                             : MessageBar::Warning, n->text);
        for (int k = 0; k < 2 && n->actions[k]; k++)
            bar->addButton(n->labels[k],
                           [v = tv, what = n->actions[k]] { vault_act(v, what); });
        notes->layout()->addWidget(bar);
    }
    notes->setVisible(now->len);
}

void FolderPage::showEvent(QShowEvent *e)
{
    Page::showEvent(e);
    relayout();                     /* all have the same settings for this */
    if (sorted_as != (settings.sort_key | settings.sort_descending << 2 |
                      settings.folders_first << 3))
        sort();
}

void FolderPage::sort()
{
    sorted_as = settings.sort_key | settings.sort_descending << 2 | settings.folders_first << 3;
    model->sortAnew();
    view->relayout();
    win->showCurrent();
}

void FolderPage::relayout()
{
    QSignalBlocker quiet(size);
    size->setValue(settings.qt_zoom);
    view->relayout();
    view->scrollTo(view->currentIndex());
}

void FolderPage::zoom(int to)
{
    to = qBound(0, to, 12);
    if (to == settings.qt_zoom)
        return;
    settings.qt_zoom = to;
    settings_save();
    relayout();
    win->showCurrent();
}

void FolderPage::settingsChanged()
{
    folder_settings_changed(folder);
    relayout();
    showStatus();
}

void FolderPage::takeFocus()
{
    if (!view->currentIndex().isValid())
        view->toStart();
    view->setFocus();
}

/* ---- what is selected ------------------------------------------------------------------ */

void FolderPage::selectionChanged()
{
    if (!view)
        return;
    showStatus();
    if (win->current() == this)
        win->showCurrent();
}

GPtrArray *FolderPage::selected() const
{
    GPtrArray *files = g_ptr_array_new_with_free_func(g_object_unref);
    for (int row : view->selectedRows())
        g_ptr_array_add(files, g_object_ref(model->at(row)));
    return files;
}

TfFile *FolderPage::only() const
{
    const QList<int> rows = view->selectedRows();
    return rows.size() == 1 ? model->at(rows[0]) : nullptr;
}

QByteArray FolderPage::selectedPath() const
{
    const TfFile *f = only();
    return f ? QByteArray(f->path) : QByteArray();
}

static const char *or_null(const QByteArray &s)
{
    return s.isEmpty() ? nullptr : s.constData();
}

bool FolderPage::select(const char *which)
{
    const int row = model->rowOf(which && *which ? which : nullptr);
    if (row < 0)
        return false;
    view->setCurrentIndex(model->index(row));
    view->scrollTo(model->index(row));
    return true;
}

GPtrArray *FolderPage::playlist(FileKind wanted) const
{
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < model->rowCount(); i++)
        if (model->at(i)->kind == wanted)
            g_ptr_array_add(paths, g_strdup(model->at(i)->path));
    return paths;
}

/* ======================================================================== */
/* Searching                                                                 */
/* ======================================================================== */

void FolderPage::searchStart()
{
    g_autoptr(GError) e = nullptr;
    const QByteArray text = field->text().toUtf8();
    typed.stop();
    if (!folder_dir(folder))
        return;
    emptied = text.isEmpty() && folder_query(folder);
    if (!text.isEmpty())
        view->setWide(true);
    const bool fine = folder_search(folder, text, &e);
    QPalette p;
    if (!fine)
        p.setColor(QPalette::Text, QColor(0xda, 0x44, 0x53));
    field->setPalette(p);
    field->setToolTip(fine ? QString() : QString::fromUtf8(e->message));
}

/* What was searched for must not stay in the field, or the next search would be added to
 * it. */
void FolderPage::searchForget()
{
    QSignalBlocker quiet(field);
    typed.stop();
    entered = false;
    field->clear();
    search_bar->hide();
}

void FolderPage::searchClose()
{
    searchForget();
    if (folder_query(folder))
        folder_search(folder, "", nullptr);
    takeFocus();
    win->showCurrent();
}

/* From the search box into the list. A single match is what was meant. */
void FolderPage::toMatches(bool and_open)
{
    entered = false;
    if (!model->rowCount())
        return;
    view->setCurrentIndex(model->index(0));
    view->setFocus();
    if (and_open && model->rowCount() == 1)
        open(model->at(0), model->at(0)->kind);
}

bool FolderPage::escape()
{
    if (searching())
        searchClose();
    else if (view->selectedCount())
        view->clearRows();
    else
        return false;
    return true;
}

bool FolderPage::eventFilter(QObject *o, QEvent *e)
{
    if (o == view && e->type() == QEvent::Resize)
        QTimer::singleShot(0, this, [this] { placeNote(); });
    if (o == field && e->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent *>(e)->key() == Qt::Key_Down && !folder_busy(folder)) {
        toMatches(false);
        return true;
    }
    return Page::eventFilter(o, e);
}

/* ======================================================================== */
/* Going around, and opening                                                 */
/* ======================================================================== */

void FolderPage::go(const char *dir)
{
    folder_go(folder, dir, or_null(selectedPath()));
}

/* As by the location bar: on the way up, the folder one comes from gets selected. */
void FolderPage::goTo(const QByteArray &dir, const QByteArray &which)
{
    if (which.isEmpty())
        folder_go_above(folder, dir, or_null(selectedPath()));
    else
        folder_show(folder, dir, which);
}

/* The buttons at the side of a mouse. */
void FolderPage::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::BackButton)
        run(BACK);
    else if (e->button() == Qt::ForwardButton)
        run(FORWARD);
}

void FolderPage::activated(int row, bool in_new_tab)
{
    const Ref<TfFile> f = model->at(row);
    open(f, f->kind, in_new_tab);
}

void FolderPage::open(TfFile *f, FileKind as, bool in_new_tab)
{
    const char *why;
    const FileKind found = tf_file_open_as(f, vault, as, &why);
    entered = false;
    if (found == FILE_FOLDER && in_new_tab) {
        win->openTab(tv, f->path, true);
    } else if (found == FILE_FOLDER) {
        go(f->path);
    } else if (found == FILE_LINK) {
        g_autoptr(TfFile) target = tf_file_follow(f, vault);
        if (target)
            open(target, target->kind, in_new_tab);
    } else if (found == FILE_OTHER || found == FILE_ARCHIVE) {
        openElsewhere(f, why, in_new_tab);
    } else if (Page *there = win->viewerOf(tv, f->path, found); found == FILE_TEXT && there) {
        win->bring(there);          /* two of them would undo each other's changes */
    } else {
        Viewer *v = found == FILE_IMAGE  ? image_page(this, f->path)
                    : found == FILE_TEXT ? text_page(this, f->path)
                    : found == FILE_PDF  ? pdf_page(this, f->path)
                                         : media_page(this, f->path, found == FILE_VIDEO);
        if (in_new_tab)
            win->add(v, this, true);
        else
            win->cover(this, v);
    }
}

/* There is no viewer, or none that would work here. */
void FolderPage::openElsewhere(TfFile *f, const char *why, bool in_new_tab)
{
    QStringList labels = {"Cancel", "Show as text"};
    if (settings.allow_open_with)
        labels << "Other program…";
    ask(this, QStringLiteral("“%1” cannot be shown here").arg(f->shown), QString::fromUtf8(why),
        labels, Dialog::Plain, [this, file = Ref<TfFile>(f), in_new_tab](int response) {
            if (response == 1)
                open(file, FILE_TEXT, in_new_tab);
            else if (response == 2)
                vault_open_file(tv, file->path);
        });
}

/* ======================================================================== */
/* What can be done                                                          */
/* ======================================================================== */

bool FolderPage::can(Command what) const
{
    const bool here = folder_dir(folder), found = folder_query(folder);
    const bool change = here && !vault_read_only(vault);
    const int chosen = view->selectedCount();
    switch (what) {
    case BACK:
    case FORWARD:
        return folder_can_step(folder, what == BACK ? -1 : 1);
    case UP:
        return here && path != "/";
    case REFRESH:
    case FIND:
    case NEW_TAB:
        return here;
    case NEW_FOLDER:
    case NEW_FILE:
    case IMPORT_FILES:
    case IMPORT_FOLDERS:
        return change && !found;
    case PASTE:
        return change && !found && can_paste;
    case EXPORT:
        return chosen && settings.allow_export;
    case COPY:
        return chosen;
    case CUT:
    case REMOVE:
        return chosen && change;
    case RENAME:
        return chosen == 1 && change;
    case SELECT_ALL:
        return model->rowCount();
    case LARGER:
        return settings.qt_zoom < 12;
    case SMALLER:
        return settings.qt_zoom > 0;
    case USUAL_SIZE:
        return settings.qt_zoom != 4;
    default:
        return false;
    }
}

void FolderPage::run(Command what)
{
    g_autoptr(GPtrArray) files = selected();
    switch (what) {
    case BACK:
    case FORWARD:
        folder_step(folder, what == BACK ? -1 : 1, or_null(selectedPath()));
        break;
    case UP:
        folder_up(folder);
        break;
    case REFRESH:
        folder_refresh(folder);
        break;
    case FIND:
        if (searching()) {
            searchClose();
        } else {
            search_bar->show();
            field->setFocus();
        }
        break;
    case NEW_TAB:
        win->openTab(tv, path, false);
        break;
    case NEW_FOLDER:
        askName(MAKE_FOLDER, nullptr);
        break;
    case NEW_FILE:
        askName(MAKE_FILE, nullptr);
        break;
    case RENAME:
        askName(MAKE_FILE, only());
        break;
    case IMPORT_FILES:
    case IMPORT_FOLDERS:
        askFiles(what == IMPORT_FOLDERS);
        break;
    case EXPORT:
        files_export(tv, files);
        break;
    case REMOVE:
        files_delete(tv, files);
        break;
    case CUT:
    case COPY:
        toClipboard(what == CUT);
        break;
    case PASTE:
        pasteInto(path);
        break;
    case SELECT_ALL:
        view->selectAll();
        break;
    case LARGER:
    case SMALLER:
        zoom(settings.qt_zoom + (what == LARGER ? 1 : -1));
        break;
    case USUAL_SIZE:
        zoom(4);
        break;
    default:
        break;
    }
}

void FolderPage::toClipboard(bool cut)
{
    g_autoptr(GPtrArray) files = selected();
    g_auto(GStrv) paths = files_paths(files);
    char n[32];
    if (!files->len)
        return;
    Parcel *p = parcel_new(tv, paths, cut);
    QGuiApplication::clipboard()->setMimeData(parcel_mime(parcel_ref(p)));
    clip_set(p);
    parcel_unref(p);
    toast(cut ? "%s ready to be moved" : "%s copied", format_items(files->len, n));
}

void FolderPage::pasteInto(const char *dest)
{
    QClipboard *c = QGuiApplication::clipboard();
    const QMimeData *m = c->mimeData();
    if (Parcel *given = parcel_in(m)) {
        Parcel *p = parcel_ref(given);
        if (parcel_deliver(p, tv, dest, p->cut, true) && p->cut)
            c->clear();
        parcel_unref(p);
    } else if (m && m->hasUrls()) {
        GSList *files = files_in(m);
        files_import(tv, files, dest);
        g_slist_free_full(files, g_object_unref);
    }
}

/* f: to be renamed, or NULL */
void FolderPage::askName(MakeKind what, TfFile *f)
{
    const QString initial = f ? QString::fromUtf8(f->shown)
                              : what == MAKE_FILE ? "New note.txt" : "";
    const int stem = name_without_ending(initial.toUtf8(), f && f->kind == FILE_FOLDER);
    const QByteArray old = f ? f->path : "";
    ask_name(this, f ? "Rename" : what == MAKE_FILE ? "Name of the new text file"
                                                    : "Name of the new folder",
             initial, stem, f ? "Rename" : "Create", [this, what, old](const QString &text) {
                 if (old.isEmpty())
                     folder_make(folder, what, text.toUtf8());
                 else
                     folder_rename(folder, old, text.toUtf8());
             });
}

/* They go where one was when asking, even if somebody goes on meanwhile. */
void FolderPage::askFiles(bool folders)
{
    const std::shared_ptr<Vault> open(vault_ref(vault), vault_unref);
    choose_files(folders ? QFileDialog::Directory : QFileDialog::ExistingFiles,
                 folders ? "Import folders into the vault" : "Import files into the vault",
                 "Import", {}, [to = tv, open, into = path](const QStringList &paths) {
                     GSList *files = nullptr;
                     for (qsizetype i = paths.size(); i-- > 0;)
                         files = g_slist_prepend(
                             files, g_file_new_for_path(QFile::encodeName(paths[i])));
                     if (files && to->vault == open.get())
                         files_import(to, files, into);
                     else if (files)
                         toast("“%s” was locked meanwhile", to->name);
                     g_slist_free_full(files, g_object_unref);
                 });
}

void FolderPage::drag()
{
    g_autoptr(GPtrArray) files = selected();
    g_auto(GStrv) paths = files_paths(files);
    char n[32];
    if (!files->len)
        return;
    const auto *first = (const TfFile *)files->pdata[0];
    const QString name = QString::fromUtf8(first->shown);
    drag_out(view, parcel_mime(parcel_new(tv, paths, false)), file_icon(first->kind, name),
             files->len == 1 ? name : QString(format_items(files->len, n)),
             Qt::CopyAction | Qt::MoveAction);
}

/* ---- the menu -------------------------------------------------------------------------- */

/* For the files that are selected. */
void FolderPage::addFileItems(QMenu *m, const GPtrArray *files)
{
    static const char *const names[] = {"Image", "Video", "Audio", "Text", "PDF"};
    const Ref<TfFile> one = files->len == 1 ? (TfFile *)files->pdata[0] : nullptr;
    const auto item = [this](QMenu *to, const char *sign, const QString &text, Func func) {
        QAction *a = to->addAction(text);
        if (*sign)
            a->setIcon(::icon(sign));
        connect(a, &QAction::triggered, this, std::move(func));
        return a;
    };
    if (one)
        m->setDefaultAction(item(m, "document-open", "Open",
                                 [this, one] { open(one, one->kind); }));
    if (one)
        item(m, "tab-new", "Open in new tab", [this, one] { open(one, one->kind, true); });
    if (one && S_ISREG(one->mode)) {
        QMenu *as = m->addMenu("Open as");
        for (int k = FILE_IMAGE; k <= FILE_PDF; k++)
            item(as, "", names[k - FILE_IMAGE], [this, one, k] { open(one, FileKind(k)); });
        if (settings.allow_open_with)
            item(m, "", "Open with other program…", [this, one] {
                vault_open_file(tv, one->path);
            });
    }
    if (one && folder_query(folder))
        item(m, "folder-open", "Show in its folder", [this, one] {
            g_autofree char *dir = vault_path_parent(one->path);
            folder_show(folder, dir, one->path);
        });
    m->addSeparator();
    if (can(CUT))
        m->addAction(win->action(CUT));
    m->addAction(win->action(COPY));
    if (one && one->kind == FILE_FOLDER && can(PASTE))
        item(m, "edit-paste", "Paste into folder", [this, one] { pasteInto(one->path); });
    m->addSeparator();
    for (bool back : {false, true})
        if (const char *label = files_can_convert(tv, files, back))
            item(m, "image", label, [this, back] {
                g_autoptr(GPtrArray) now = selected();
                files_convert(tv, now, back);
            });
    for (Command c : {EXPORT, RENAME, REMOVE})
        if (can(c))
            m->addAction(win->action(c));
}

void FolderPage::showMenu(const QPoint &where)
{
    g_autoptr(GPtrArray) files = selected();
    if (!folder_dir(folder))
        return;
    auto *m = new QMenu(this);
    m->setAttribute(Qt::WA_DeleteOnClose);
    if (files->len) {
        addFileItems(m, files);
    } else {
        for (Command c : {NEW_FOLDER, NEW_FILE, IMPORT_FILES, IMPORT_FOLDERS})
            if (can(c))
                m->addAction(win->action(c));
        m->addSeparator();
        for (Command c : {PASTE, SELECT_ALL, REFRESH})
            if (can(c))
                m->addAction(win->action(c));
        m->addSeparator();
        win->addViewMenus(m);
    }
    m->popup(where);
}
