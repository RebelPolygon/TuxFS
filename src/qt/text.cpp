/* TuxFS - reading and writing text.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * app/text.c knows about bytes and characters. */
#include "ui.h"

/* ---- the editor ------------------------------------------------------------------------ */

/* Gives back exactly the characters it was given. Qt's widget would not: some of them end a
 * line, whatever kind of line end they are. While they are in it, others stand for them. */
class Editor : public SecretText {
public:
    explicit Editor(const Vault *v) : SecretText(v) {}
    void load(const char *text);
    QByteArray whole() const { return plain(document()->toRawText()).toUtf8(); }
protected:
    QString plain(QString text) const override;
    void keyPressEvent(QKeyEvent *e) override;
private:
    QList<std::pair<QChar, QChar>> stand_ins;   /* the real one, and what is shown */
};

void Editor::load(const char *text)
{
    QString s = QString::fromUtf8(text);
    if (g_str_has_prefix(text, "\xef\xbb\xbf"))
        s.prepend(QChar(0xfeff));               /* Qt takes it for a mark and drops it */
    stand_ins.clear();
    for (const QChar real : {QChar('\r'), QChar(QChar::ParagraphSeparator), QChar(0xfdd0),
                             QChar(0xfdd1)}) {
        if (!s.contains(real))
            continue;
        QChar other = real == QChar('\r') ? QChar(0x240d) : QChar(0xe000);
        while (s.contains(other))
            other = other.unicode() < 0xe000 ? QChar(0xe000) : QChar(other.unicode() + 1);
        s.replace(real, other);
        stand_ins << std::pair(real, other);
    }
    setPlainText(s);
}

QString Editor::plain(QString text) const
{
    text.replace(QChar::ParagraphSeparator, '\n');
    for (const auto &[real, other] : stand_ins)
        text.replace(other, real);
    return text;
}

/* With Shift, Return would make a line end that other programs do not know. */
void Editor::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Return && e->modifiers() == Qt::ShiftModifier) {
        QKeyEvent plain_return(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
        SecretText::keyPressEvent(&plain_return);
    } else {
        SecretText::keyPressEvent(e);
    }
}

/* ---- the page -------------------------------------------------------------------------- */

class TextPage : public Viewer {
public:
    TextPage(FolderPage *from, const char *path);
    ~TextPage() override;
    QString title() const override;
    void takeFocus() override { editor->setFocus(); }
    bool can(Command what) const override;
    void run(Command what) override;
    bool searching() const override { return find_bar->isVisibleTo(this); }
    bool escape() override;
    bool unsaved() const override { return loaded && editor->document()->isModified(); }
    void save(std::function<void(bool ok)> func) override;
    QString rescue() override;
protected:
    void settle(Func func) override;
    void resizeEvent(QResizeEvent *e) override;
private:
    void shown(const char *text, const char *problem);
    void store(bool force);
    void stored(bool by_others, const char *problem);
    void tellSaved(bool ok);                    /* whoever waits for it */
    void find(const QString &what, int step);
    void showState();
    TextFile *file;
    Editor   *editor;
    FindBar  *find_bar;
    QLabel   *info;
    Spinner  *spinner;
    QAction  *wrap;
    bool      loaded = false, saving = false;
    quint64   serial = 0, saved_serial = 0;     /* serial goes up with every change */
    std::function<void(bool)> then;             /* waits for all to be saved */
    QString   rescued;                          /* the name it got when at this serial */
    quint64   rescued_serial = 0;
};

TextPage::TextPage(FolderPage *files, const char *p)
    : Viewer(files->tv, FILE_TEXT, p), file(text_file_new(vault, p)), editor(new Editor(vault)),
      find_bar(new FindBar("Find in this text", editor,
                           [this](const QString &what, int step) { find(what, step); })),
      info(small_label()), spinner(new Spinner(32, editor))
{
    auto *all = new QVBoxLayout(this);
    bar->addAction(win->action(SAVE));
    static_cast<QToolButton *>(bar->widgetForAction(win->action(SAVE)))
        ->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    wrap = act("wrap", "Wrap long lines", "", [this] {
        settings.wrap_text = wrap->isChecked();
        settings_save();
        editor->setLineWrapMode(settings.wrap_text ? QPlainTextEdit::WidgetWidth
                                                   : QPlainTextEdit::NoWrap);
    });
    wrap->setCheckable(true);
    wrap->setChecked(settings.wrap_text);
    bar->addAction(wrap);
    bar->finish();
    editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor->setTabStopDistance(8 * QFontMetricsF(editor->font()).horizontalAdvance(' '));
    editor->setFrameShape(QFrame::NoFrame);
    editor->document()->setDocumentMargin(14);
    editor->setLineWrapMode(settings.wrap_text ? QPlainTextEdit::WidgetWidth
                                               : QPlainTextEdit::NoWrap);
    editor->setReadOnly(true);
    editor->setInputMethodHints(Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
    editor->setAccessibleName(name_of(p));
    info->setWordWrap(false);
    info->setContentsMargins(16, 8, 16, 8);
    all->setContentsMargins(0, 0, 0, 0);
    all->setSpacing(0);
    all->addWidget(bar);
    all->addWidget(find_bar);
    all->addWidget(new Line(Qt::Horizontal));
    all->addWidget(editor, 1);
    all->addWidget(new Line(Qt::Horizontal));
    all->addWidget(info);

    connect(editor, &QPlainTextEdit::textChanged, this, [this] { serial++; });
    connect(editor, &QPlainTextEdit::cursorPositionChanged, this, [this] { showState(); });
    connect(editor, &QPlainTextEdit::copyAvailable, this, [this] {
        if (win->current() == this)
            win->showCurrent();
    });
    connect(editor->document(), &QTextDocument::modificationChanged, this, [this] {
        something_to_lose();
        win->changed(this);
    });
    text_file_load(file, [](const char *text, const char *problem, gpointer page) {
        ((TextPage *)page)->shown(text, problem);
    }, this);
}

TextPage::~TextPage()
{
    text_file_free(file);
    loaded = false;
    tellSaved(false);
}

QString TextPage::title() const
{
    return unsaved() ? "• " + Viewer::title() : Viewer::title();
}

void TextPage::showState()
{
    if (!loaded)
        return;
    const QTextCursor at = editor->textCursor();
    const int column = int(at.block().text().left(at.positionInBlock()).toUcs4().size());
    info->setText(QStringLiteral("%1%2%3 · line %4, column %5")
                      .arg(file->cut_up ? "read-only, as very long lines are broken up · "
                           : file->read_only ? "read-only · " : "",
                           file->encoding, file->crlf ? ", Windows line ends" : "")
                      .arg(at.blockNumber() + 1).arg(column + 1));
}

void TextPage::shown(const char *text, const char *problem)
{
    spinner->hide();
    if (problem) {
        ask(this, "The file cannot be shown", QString::fromUtf8(problem), {"OK"}, Dialog::Plain,
            [this](int) { failed(); });
        return;
    }
    editor->load(text);
    editor->document()->setModified(false);
    editor->setReadOnly(file->read_only);
    editor->setTextInteractionFlags(editor->textInteractionFlags() |
                                    Qt::TextSelectableByKeyboard);
    bar->widgetForAction(win->action(SAVE))->setVisible(!file->read_only);
    loaded = true;
    showState();
    win->changed(this);
}

void TextPage::resizeEvent(QResizeEvent *e)
{
    Viewer::resizeEvent(e);
    spinner->move(editor->rect().center() - spinner->rect().center());
}

/* ---- saving ---------------------------------------------------------------------------- */

void TextPage::tellSaved(bool ok)
{
    if (const auto func = std::exchange(then, nullptr))
        func(ok);
}

void TextPage::store(bool force)
{
    if (saving || file->read_only || !loaded)
        return;
    const QByteArray text = editor->whole();
    saving = true;
    saved_serial = serial;
    text_file_save(file, text, force, [](bool changed, const char *problem, gpointer page) {
        ((TextPage *)page)->stored(changed, problem);
    }, this);
    win->changed(this);
}

void TextPage::stored(bool by_others, const char *problem)
{
    saving = false;
    if (by_others) {
        ask(this, "The file was changed by somebody else",
            "Another program wrote to it after it was opened here. Saving replaces that with "
            "your text.", {"Cancel", "Overwrite"}, Dialog::Destructive, [this](int response) {
                if (response == 1)
                    store(true);
                else
                    tellSaved(false);
            });
    } else if (problem) {
        g_autofree char *body = g_strdup_printf(
            "%s. The text is still here; try again, or copy it elsewhere.", problem);
        tell("The file was not saved", body);
        tellSaved(false);
    } else if (saved_serial == serial) {
        editor->document()->setModified(false);
        toast("Saved");
        tellSaved(true);
    } else if (then) {
        store(false);               /* what was typed in the meantime, too */
    }
    showState();
    win->changed(this);
}

void TextPage::save(std::function<void(bool)> func)
{
    tellSaved(false);               /* somebody else has the say now */
    if (!unsaved()) {
        func(true);
        return;
    }
    then = std::move(func);
    store(false);
}

/* It still counts as not saved, in case the vault stays open after all. */
QString TextPage::rescue()
{
    if (rescued.isEmpty() || rescued_serial != serial) {
        rescued = take(text_file_rescue(file, editor->whole()));
        rescued_serial = serial;
    }
    return rescued;
}

void TextPage::settle(Func func)
{
    if (!unsaved()) {
        func();
        return;
    }
    win->bring(this);
    ask(this, QStringLiteral("Save the changes to “%1”?").arg(Viewer::title()),
        "Without saving, what you changed is lost.", {"Cancel", "Discard", "Save"},
        Dialog::Plain, [this, func](int response) {
            if (response == 1)
                func();
            else if (response == 2)
                save([page = QPointer<TextPage>(this), func](bool ok) {
                    if (ok && page)
                        func();
                });
        });
}

/* ---- finding --------------------------------------------------------------------------- */

void TextPage::find(const QString &what, int step)
{
    QTextCursor at = editor->textCursor();
    const auto flags = step < 0 ? QTextDocument::FindBackward : QTextDocument::FindFlags();
    if (what.isEmpty()) {
        find_bar->say({});
        return;
    }
    if (!step)                      /* it may still fit where it was found so far */
        at.setPosition(at.selectionStart());
    QTextCursor found = editor->document()->find(what, at, flags);
    if (found.isNull()) {           /* go around */
        at.movePosition(step < 0 ? QTextCursor::End : QTextCursor::Start);
        found = editor->document()->find(what, at, flags);
    }
    find_bar->say(found.isNull() ? "Not found" : "");
    if (!found.isNull())
        editor->setTextCursor(found);
}

/* ---- what the window asks -------------------------------------------------------------- */

bool TextPage::can(Command what) const
{
    switch (what) {
    case FIND:
    case FIND_NEXT:
    case FIND_PREVIOUS:
    case SELECT_ALL:
    case LARGER:
    case SMALLER:
    case USUAL_SIZE:
        return loaded;
    case SAVE:
        return unsaved() && !saving;
    case COPY:
        return editor->textCursor().hasSelection();
    case CUT:
        return editor->textCursor().hasSelection() && !editor->isReadOnly();
    case PASTE:
        return loaded && !editor->isReadOnly();
    default:
        return Viewer::can(what);
    }
}

void TextPage::run(Command what)
{
    switch (what) {
    case FIND:
        find_bar->toggle();
        break;
    case FIND_NEXT:
    case FIND_PREVIOUS:
        find_bar->step(what == FIND_NEXT ? 1 : -1);
        break;
    case SAVE:
        store(false);
        break;
    case CUT:
        editor->cut();
        break;
    case COPY:
        editor->copy();
        break;
    case PASTE:
        editor->paste();
        break;
    case SELECT_ALL:
        editor->selectAll();
        break;
    case LARGER:
        editor->zoomIn();
        break;
    case SMALLER:
        editor->zoomOut();
        break;
    case USUAL_SIZE:
        editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        break;
    default:
        Viewer::run(what);
    }
}

bool TextPage::escape()
{
    if (!searching())
        return false;
    find_bar->close();
    return true;
}

Viewer *text_page(FolderPage *from, const char *path)
{
    return new TextPage(from, path);
}
