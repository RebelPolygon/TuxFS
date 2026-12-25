/* TuxFS - what the parts of the Qt front end share.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * None of these classes has signals, slots or properties of its own, so none has to go
 * through "moc". One that has to tell another something calls it. */
#ifndef TUXFS_QT_UI_H
#define TUXFS_QT_UI_H

#include <QtWidgets>
#include <functional>
#include <gio/gio.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

extern "C" {                        /* these are only made for C */
#include "core/mount.h"
#include "core/ops.h"
#include "core/pack.h"
#include "core/repair.h"
#include "core/vault.h"
}
#include "app/files.h"
#include "app/front.h"
#include "app/play.h"

class FileModel;
class FileView;
class FolderPage;

typedef std::function<void()> Func;

/* ======================================================================== */
/* widgets.cpp                                                               */
/* ======================================================================== */

/* A reference to a GObject. */
template <typename T> class Ref {
public:
    Ref(T *object = nullptr) : p(object ? (T *)g_object_ref(object) : nullptr) {}
    Ref(const Ref &r) : Ref(r.p) {}
    Ref(Ref &&r) noexcept : p(std::exchange(r.p, nullptr)) {}
    ~Ref() { if (p) g_object_unref(p); }
    Ref &operator=(Ref r) { std::swap(p, r.p); return *this; }
    operator T *() const { return p; }
    T *operator->() const { return p; }
private:
    T *p;
};

QString take(char *text);                       /* frees it */
QString name_of(const char *path);              /* its last part, for showing */
/* Calls func whenever object emits this signal, for as long as who exists. */
void    on_signal(gpointer object, const char *signal, QObject *who, Func func);
/* Runs work in a thread, then done in the main one. */
void    in_background(Func work, Func done);

/* From the desktop's theme or, if it has none, one of ours. */
QIcon   icon(const char *name);
/* For items: some themes have other colours for what is selected while the window is not
 * active, but Qt does not choose them for us. */
void        use_colours(QStyleOptionViewItem *o);
QIcon::Mode icon_mode(const QPalette &p, bool selected);
QIcon   file_icon(FileKind kind, const QString &name);
/* For what matters less. */
QColor  dimmed(const QColor &text, const QColor &background);
QLabel *text_label(const QString &text = {}, bool dim = false);    /* wraps */
QFont   small_font(const QWidget *on);
QLabel *small_label(const QString &text = {});                     /* dim, too */
QLabel *heading(const QString &text, double scale = 1.25);
/* What has a "&" in it would lose that in menus, on tabs and buttons. */
QString literal(QString text);
/* keys: with blanks between them, and "_" for those within a name; the first one is told in
 * the tooltip */
void    set_keys(QAction *a, const char *keys);
/* Lets the Tab key get to the buttons of a bar. Return and the space bar then press the
 * one that has the keyboard, whatever else these are for. */
void    keys_for_buttons(QWidget *bar);

/* Something to know about, above what it is about. */
class MessageBar : public QFrame {
public:
    enum Tone { Good, Warning, Bad };
    MessageBar(Tone tone, const QString &text);
    void setText(const QString &text);
    void addButton(const QString &label, Func func);
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QColor colour() const;
    Tone    tone;
    QLabel *label;
};

class Spinner : public QWidget {                /* runs while it is visible */
public:
    explicit Spinner(int size = 22, QWidget *parent = nullptr);
protected:
    void showEvent(QShowEvent *) override { timer.start(90, this); }
    void hideEvent(QHideEvent *) override { timer.stop(); }
    void timerEvent(QTimerEvent *) override { step++; update(); }
    void paintEvent(QPaintEvent *) override;
private:
    QBasicTimer timer;
    int         step = 0;
};

/* A title with an arrow; what belongs to it is shown while the button is checked. */
class Unfolder : public QToolButton {
public:
    explicit Unfolder(const QString &title);
};

class Expander : public QWidget {
public:
    Expander(const QString &title, QWidget *contents);
};

/* Empties a field and overwrites what it had in memory. */
void wipe(QLineEdit *field);

/* Input methods get neither the text nor what is selected, also while it can be read. */
class PasswordEdit : public QLineEdit {
public:
    PasswordEdit();
    ~PasswordEdit() override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
};

/* What is in a field, for as long as a function needs it. */
class Secret {
public:
    explicit Secret(const QLineEdit *field) : bytes(field->text().toUtf8()) {}
    ~Secret() { bytes.fill(0); }
    operator const char *() const { return bytes.constData(); }
private:
    Q_DISABLE_COPY(Secret)
    QByteArray bytes;
};

/* Text out of a vault. What is copied from it goes away when the vault is locked. */
class SecretText : public QPlainTextEdit {
public:
    explicit SecretText(const void *from) : owner(from) {}
protected:
    QMimeData *createMimeDataFromSelection() const override;
    virtual QString plain(QString text) const;  /* as it is outside of the widget */
private:
    const void *owner;
};

/* A bar for finding text in what a viewer shows, hidden at first. step is 0 when something
 * else is looked for, 1 for the next and -1 for the previous match. text is empty when that
 * is over. */
class FindBar : public QWidget {
public:
    typedef std::function<void(const QString &text, int step)> Find;
    FindBar(const QString &hint, QWidget *content, Find func);
    void open();
    void close();                               /* the keyboard goes to content */
    void toggle();
    void step(int by) { find(field->text(), by); }
    void say(const QString &text) { found->setText(text); }
private:
    QLineEdit *field;
    QLabel    *found;
    QWidget   *content;
    Find       find;
};

/* ======================================================================== */
/* dialogs.cpp                                                               */
/* ======================================================================== */

/* Asks something. The buttons are in the order given; the last one is the usual one unless
 * it destroys something, then it is the first. The answer is the number of the one that was
 * pressed or -1, and comes in any case. It is never waited for. */
class Dialog : public QDialog {
public:
    typedef std::function<void(int response)> Answer;
    enum Style { Plain, Destructive, NoIcon };
    Dialog(const QString &title, const QString &body, const QStringList &labels,
           Answer answer, Style style = Plain);
    void add(QWidget *w);                       /* below the text */
    void addPicture(const QIcon &sign, int side);       /* at its side */
    void setStandard(int button);
    void belongTo(const void *whom) { owner = whom; }
    void done(int result) override;
    /* As if those that belong to something had been closed. */
    static void dismiss(const void *owner);
protected:
    virtual void pressed(int button);
    void showEvent(QShowEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;
    QList<QPushButton *> buttons;
    QHBoxLayout *row;                           /* of the buttons */
    QVBoxLayout *texts, *outer;
private:
    void fit();
    QWidget     *content;
    QScrollArea *scroll;
    Answer       answer;
    const void  *owner = nullptr;
    bool         wide = false;
};

/* owner: what the question belongs to, usually the page that asks it. */
void ask(const void *owner, const QString &title, const QString &body,
         const QStringList &labels, Dialog::Style style, Dialog::Answer answer);
/* Asks for a name. func is only called if there is one. The first select characters of
 * initial are selected; -1: all. */
void ask_name(const void *owner, const QString &title, const QString &initial, int select,
              const QString &ok, std::function<void(const QString &)> func);
/* For files and folders of this computer. It starts where the last one led to, which is
 * only known until the program ends. save_as: a name for a new file. No paths: nothing was
 * chosen. */
void choose_files(QFileDialog::FileMode mode, const QString &title, const QString &accept,
                  const QStringList &filters,
                  std::function<void(const QStringList &paths)> func,
                  const QString &save_as = {});

/* ======================================================================== */
/* transfer.cpp - the clipboard, and dragging                                */
/* ======================================================================== */

/* Clipboard managers are asked not to keep it. */
QMimeData *secret_mime(const QString &text, const void *owner);
/* Copies text for some seconds (0: until clipboard_forget() for the same owner). */
void       copy_secret(const QString &text, const void *owner, int seconds);
void       clipboard_forget(const void *owner);

QMimeData *parcel_mime(Parcel *p);              /* takes over p */
Parcel    *parcel_in(const QMimeData *m);       /* or NULL */
/* What becomes of something that is dropped into this folder. Qt::IgnoreAction: nothing. */
Qt::DropAction drop_action(const QDropEvent *e, TfVault *to, const char *dest);
void       take_drop(QDropEvent *e, TfVault *to, const char *dest);
GSList    *files_in(const QMimeData *m);        /* of GFile */
/* Does not return before it was dropped, while everything else goes on. */
void       drag_out(QWidget *from, QMimeData *m, const QIcon &icon, const QString &label,
                    Qt::DropActions actions);
/* Deletes a page, but not one that is just being dragged from. */
void       dispose(QWidget *w);

/* ======================================================================== */
/* page.cpp                                                                  */
/* ======================================================================== */

/* What menus, the toolbar and keys ask of the page that is shown. */
enum Command { BACK, FORWARD, UP, REFRESH, FIND, FIND_NEXT, FIND_PREVIOUS, NEW_FOLDER,
               NEW_FILE, IMPORT_FILES, IMPORT_FOLDERS, EXPORT, CUT, COPY, PASTE, SELECT_ALL,
               RENAME, REMOVE, SAVE, LARGER, SMALLER, USUAL_SIZE, NEW_TAB, N_COMMANDS };

/* What a tab shows. */
class Page : public QWidget {
public:
    enum Kind { Welcome, Locked, Files, File };
    Page(Kind kind, TfVault *tv, const char *path);
    ~Page() override;
    const Kind kind;
    const Ref<TfVault> tv;          /* NULL for the one that greets */
    Vault *const vault;             /* a reference; NULL while it is locked */
    QByteArray path;                /* of the file or folder that is shown */
    quint64 used = 0;               /* goes up; the highest one is the latest */
    virtual QString title() const;  /* for the tab */
    virtual QIcon icon() const;
    virtual void takeFocus() { setFocus(); }
    virtual bool can(Command what) const { return false; }
    virtual void run(Command what) {}
    virtual bool searching() const { return false; }
    /* Whether Escape was of use here. */
    virtual bool escape() { return false; }
    /* The user closes it: may ask first, then calls MainWindow::remove(). */
    virtual void leave();
    /* After a change to what the lists show. */
    virtual void settingsChanged() {}
    virtual void retry(VaultOpenFlags flags) {}     /* see front_retry() */
    /* For texts: see front_save() and front_rescue(). */
    virtual bool unsaved() const { return false; }
    virtual void save(std::function<void(bool ok)> then) { then(true); }
    virtual QString rescue() { return {}; }
    virtual void fullScreenChanged(bool on) {}
};

/* A page for one file. */
class Viewer : public Page {
public:
    Viewer(FolderPage *from, FileKind kind, const char *path);
    QString title() const override;
    QIcon icon() const override;
    bool can(Command what) const override { return what == BACK; }
    void run(Command what) override { if (what == BACK) leave(); }
    void leave() override;          /* back to the files */
protected:
    /* Something for the bar. Its keys only count while the keyboard is in this page. */
    QAction *act(const char *icon, const QString &text, const char *keys, Func func);
    QPointer<FolderPage> from;
    QToolBar *bar;
public:
    const FileKind file_kind;
};

/* One that shows pictures. In full screen its controls lie on top of them, and leave while
 * the pointer rests. */
class StageViewer : public Viewer {
public:
    StageViewer(FolderPage *from, FileKind kind, const char *path);
    void takeFocus() override { stage->setFocus(); }
    void fullScreenChanged(bool on) override;
protected:
    void setStage(QWidget *stage, QWidget *controls, bool at_top);
    void mayHide(bool may);
    void wake();
    void resizeEvent(QResizeEvent *) override { arrange(); }
    bool eventFilter(QObject *o, QEvent *e) override;
    QWidget *stage = nullptr;
private:
    void arrange();
    QWidget *controls = nullptr;
    bool     at_top = true, full = false, may_hide = true;
    QPoint   pointer;
    QTimer   rest;
};

Page *image_page(FolderPage *from, const char *path);
Page *media_page(FolderPage *from, const char *path, bool video);
Page *pdf_page(FolderPage *from, const char *path);
Page *text_page(FolderPage *from, const char *path);
Page *locked_page(TfVault *tv);
Page *welcome_page();

/* ======================================================================== */
/* folderpage.cpp                                                            */
/* ======================================================================== */

class FolderPage : public Page {
public:
    FolderPage(TfVault *tv, const char *dir, const char *select = nullptr);
    ~FolderPage() override;
    QString title() const override;
    QIcon icon() const override;
    void takeFocus() override;
    bool can(Command what) const override;
    void run(Command what) override;
    bool searching() const override { return search_bar->isVisibleTo(this); }
    bool escape() override;
    void settingsChanged() override;
    void sort();                                /* anew, as the settings say */
    void relayout();                            /* icons or a list, and how large */
    void go(const char *dir);
    void goAbove(const char *dir);              /* as by the location bar */
    bool select(const char *path);
    void open(TfFile *f, FileKind as, bool in_new_tab = false);
    /* Regular files of a kind in the order shown, for flipping through them. */
    GPtrArray *playlist(FileKind kind) const;
    /* For the view: */
    void activated(int row, bool in_new_tab);
    void showMenu(const QPoint &where);
    void drag();
    void selectionChanged();
    void zoom(int to);
    Folder *folder = nullptr;
protected:
    void showEvent(QShowEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;
private:
    void stateChanged();                        /* what app/folder.c tells */
    void arrived(const char *select, bool elsewhere);
    void makeSearchBar();
    void makeStatusBar();
    void showNotes();
    void showStatus();
    void placeNote();
    GPtrArray *selected() const;
    TfFile *only() const;                       /* the one that is selected, or NULL */
    QByteArray selectedPath() const;
    void toClipboard(bool cut);
    void pasteInto(const char *dest);
    void askName(MakeKind kind, TfFile *f);
    void askFiles(bool folders);
    void openElsewhere(TfFile *f, const char *why);
    void searchStart();
    void searchForget();
    void searchClose();
    void toMatches(bool open);
    void addFileItems(QMenu *m, const GPtrArray *files);
    FileModel   *model = nullptr;
    FileView    *view = nullptr;                /* while it is being made */
    QWidget     *notes, *search_bar, *status_bar, *note;
    QString      notes_shown;
    QLineEdit   *field;
    QLabel      *note_icon, *note_title, *note_text, *status, *space;
    Spinner     *spinner;
    QSlider     *size;
    QTimer       typed;
    int          sorted_as = -1;                /* see sort() */
    bool         entered = false;               /* Return was pressed before it was found */
    bool         emptied = false;               /* the field, to look for something else */
};

/* ======================================================================== */
/* location.cpp, vaultlist.cpp                                               */
/* ======================================================================== */

/* Where the page that is shown is, as buttons or, for typing, as text. */
class Crumb;
class LocationBar : public QWidget {
public:
    LocationBar();
    void show(Page *page);
    void edit();
    bool stopEditing();                         /* whether it was edited */
    void go(const QByteArray &dir, bool in_new_tab);
    QSize sizeHint() const override { return QSize(500, field->sizeHint().height()); }
    QSize minimumSizeHint() const override { return QSize(90, field->sizeHint().height()); }
protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override { arrange(); }
    void mousePressEvent(QMouseEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;
private:
    void arrange();
    void entered();
    void showMore();
    QPointer<Page>  page;
    QList<Crumb *>  crumbs;
    QList<QRect>    arrows;                     /* between them */
    QToolButton    *more;                       /* for those that have no space */
    QLineEdit      *field;
    QByteArray      shown;
};

/* The vaults, and what is being done with files. */
class VaultList;
class VaultPanel : public QWidget {
public:
    VaultPanel();
    QSize sizeHint() const override;
    void show(TfVault *tv);                     /* marks it */
    bool hasKeyboard() const;
    void takeFocus();
    QWidget *activities;                        /* is put elsewhere while this is hidden */
protected:
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;
private:
    VaultList *list;
};

QIcon vault_icon(TfVault *tv);

/* ======================================================================== */
/* window.cpp                                                                */
/* ======================================================================== */

class MainWindow : public QMainWindow {
public:
    MainWindow();
    void select(TfVault *tv);                   /* shows it, in the tab it has */
    void openTab(TfVault *tv, const char *dir, bool behind);
    void add(Page *page, Page *after, bool behind = false);
    void bring(Page *page) { tabs->setCurrentWidget(page); }    /* to the front */
    void remove(Page *page);
    void changed(Page *page);                   /* its title or place */
    void showCurrent();                         /* in the toolbar and the menus */
    void follow(TfVault *tv);                   /* it was locked or unlocked */
    Page *current() const { return page(tabs->currentIndex()); }
    QList<Page *> pages(TfVault *tv) const;     /* NULL: all */
    /* The files of a vault, preferably those in dir. NULL if no tab has them. */
    FolderPage *folderOf(TfVault *tv, const QByteArray &dir) const;
    Page *viewerOf(TfVault *tv, const char *path, FileKind kind) const;
    QAction *action(Command what) const { return commands[what]; }
    void addVaultActions(QMenu *menu, TfVault *tv);
    void addViewMenus(QMenu *to) const { to->addMenu(sort_menu); to->addMenu(show_menu); }
    void toast(const QString &text);
    void toggleFullScreen();
    void endFullScreen();                       /* if it was begun here */
    void saveSize();
    bool listHasKeyboard() const { return panel->hasKeyboard(); }
    void showAddMenu(QWidget *below);           /* for vaults */
    QWidget *activities() const { return panel->activities; }
protected:
    void closeEvent(QCloseEvent *e) override;
    void changeEvent(QEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    bool eventFilter(QObject *o, QEvent *e) override;
private:
    QAction *act(const char *icon, const QString &text, const char *keys, Func func);
    QAction *check(const char *icon, const QString &text, const char *keys, Func func);
    void makeActions();
    void makeMenus();
    void makeMenuBar();
    void makeToolbar();
    Page *page(int i) const { return static_cast<Page *>(tabs->widget(i)); }
    void insert(Page *page, int at);
    void replace(Page *old, Page *page);
    void vaultsChanged();                       /* the list of them */
    void tabChanged();
    void tabMenu(const QPoint &at);
    void showChecks();
    void sorted();                              /* in another way, that is */
    void escape();
    void arrange();                             /* what is visible */
    void alignLocation();
    QTabWidget  *tabs;
    VaultPanel  *panel;
    QSplitter   *splitter;
    QToolBar    *toolbar;
    QWidget     *below, *spacer;                /* for activities; see alignLocation() */
    LocationBar *location;
    QLabel      *bubble;
    QTimer       bubble_timer;
    QAction     *commands[N_COMMANDS], *lock, *lock_all, *icons, *details, *show_panel,
                *show_menubar, *full, *close_tab, *next_tab, *previous_tab, *edit_path,
                *create, *add_vault, *add_file, *prefs, *keys, *about, *quit, *main_menu,
                *sort_by[3], *descending, *folders_first, *thumbnails, *show_details,
                *folder_sizes;
    QMenu       *menu, *sort_menu, *show_menu, *vault_menu;
    bool         full_ours = false;             /* and not by the window manager */
    bool         is_full = false;
};
extern MainWindow *win;

/* ======================================================================== */
/* forms.cpp, prefs.cpp                                                      */
/* ======================================================================== */

void add_existing_show();
void add_file_show();
void prefs_show();
void keys_show();
void about_show();

/* image.cpp: at most size pixels wide and high; for threads */
QImage image_decode(GBytes *data, int size);
/* A picture on top of these pixels; it takes over the reference to them. */
QImage image_from(GBytes *pixels, int w, int h, int stride, QImage::Format format);

#endif
