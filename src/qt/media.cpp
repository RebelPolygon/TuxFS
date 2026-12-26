/* TuxFS - watching films, listening to music.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * app/player.c does the playing. */
#include "ui.h"

#define STEP_SECONDS 5

/* ---- keeping the screen on ------------------------------------------------------------- */

#define SAVER "org.freedesktop.ScreenSaver"

static bool screen_wanted;
static guint32 screen_cookie;       /* 0: it was not asked for, or not answered yet */

static void screen_call(const char *what, GVariant *args, GAsyncReadyCallback done)
{
    if (GDBusConnection *bus = g_application_get_dbus_connection(g_application_get_default()))
        g_dbus_connection_call(bus, SAVER, "/org/freedesktop/ScreenSaver", SAVER, what, args,
                               nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, done, nullptr);
    else
        g_variant_unref(g_variant_ref_sink(args));
}

static void screen_free()
{
    if (screen_cookie)
        screen_call("UnInhibit", g_variant_new("(u)", screen_cookie), nullptr);
    screen_cookie = 0;
}

static void screen_answered(GObject *src, GAsyncResult *res, gpointer)
{
    g_autoptr(GVariant) r =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr);
    if (r && g_variant_is_of_type(r, G_VARIANT_TYPE("(u)")))
        g_variant_get(r, "(u)", &screen_cookie);
    if (!screen_wanted)
        screen_free();
}

static void keep_screen_on(bool on)
{
    if (on && !screen_wanted)
        screen_call("Inhibit", g_variant_new("(ss)", "TuxFS", "Playing a video"),
                    screen_answered);
    screen_wanted = on;
    if (!on)
        screen_free();
}

/* ---- parts of the page ----------------------------------------------------------------- */

/* The picture of a film. */
class Screen : public QWidget {
public:
    Screen(bool film, Func press, Func press_twice)
        : video(film), clicked(std::move(press)), twice(std::move(press_twice)) {}
    QImage frame;
protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        QRect r(QPoint(), frame.size().scaled(size(), Qt::KeepAspectRatio));
        r.moveCenter(rect().center());
        p.fillRect(rect(), video ? QColor(Qt::black) : palette().color(QPalette::Window));
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        if (!frame.isNull())
            p.drawImage(r, frame);
    }
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton)
            clicked();
        else
            e->ignore();
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton)
            twice();
    }
private:
    const bool video;
    const Func clicked, twice;
};

/* Goes where it is clicked. */
class PlaceSlider : public QSlider {
public:
    PlaceSlider() : QSlider(Qt::Horizontal) { setFocusPolicy(Qt::NoFocus); }
protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        QStyleOptionSlider o;
        initStyleOption(&o);
        const int handle = style()->pixelMetric(QStyle::PM_SliderLength, &o, this);
        if (e->button() == Qt::LeftButton)
            setSliderPosition(QStyle::sliderValueFromPosition(
                minimum(), maximum(), int(e->position().x()) - handle / 2, width() - handle,
                o.upsideDown));
        QSlider::mousePressEvent(e);
    }
};

/* ---- the page -------------------------------------------------------------------------- */

class MediaPage : public StageViewer {
public:
    MediaPage(FolderPage *from, const char *path, bool video);
    ~MediaPage() override;
protected:
    void resizeEvent(QResizeEvent *e) override;
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
private:
    void begin();
    void stateChanged();                        /* what app/player.c tells */
    void loaded();
    void coverFound(GBytes *image);
    void makeLabels();
    void makeControls(bool several);
    void play() { player_play(player, !player_state(player)->plays); }
    void setVolume(int percent) { volume->setValue(percent); }
    void toggleSound();
    void showRepeat();
    void showChoices();
    void place();
    const bool  video;
    GPtrArray  *list;                           /* until there is a player for it */
    guint       first;
    Player     *player = nullptr;
    int         plays = -1;                     /* as shown; -1: nothing yet */
    bool        waits = false;
    Screen     *screen;
    PlaceSlider *position, *volume;
    QLabel     *time, *count, *cover, *name, *artist, *album, *words, *problem;
    QWidget    *about;                          /* the music */
    Spinner    *spinner;
    QAction    *start, *sound, *repeat, *choices;
};

MediaPage::MediaPage(FolderPage *files, const char *p, bool film)
    : StageViewer(files->tv, film ? FILE_VIDEO : FILE_AUDIO, p), video(film)
{
    list = files->playlist(file_kind);
    if (!g_ptr_array_find_with_equal_func(list, p, g_str_equal, &first)) {
        first = list->len;          /* opened "as" something */
        g_ptr_array_add(list, g_strdup(p));
    }
    screen = new Screen(film, [this] { play(); }, [this] {
        play();                     /* the first click has stopped it */
        win->toggleFullScreen();
    });
    makeLabels();
    makeControls(list->len > 1);
    if (!video)                     /* a film in a tab behind waits until it is looked at */
        begin();
}

void MediaPage::begin()
{
    static const PlayerFuncs funcs = {
        [](gpointer page) { ((MediaPage *)page)->stateChanged(); },
        [](gpointer page) { ((MediaPage *)page)->loaded(); },
        [](GBytes *pixels, int w, int h, gpointer page) {
            Screen *on = ((MediaPage *)page)->screen;
            on->frame = !pixels ? QImage() : image_from(g_bytes_ref(pixels), w, h, w * 4,
                                                        QImage::Format_RGB32);
            on->update();
        },
        [](GBytes *image, gpointer page) { ((MediaPage *)page)->coverFound(image); }};
    /* Two at once would be hard to listen to. */
    for (Page *other : win->pages(nullptr))
        if (auto *m = dynamic_cast<MediaPage *>(other); m && m->player)
            player_play(m->player, false);
    player = player_new(vault, std::exchange(list, nullptr), first, video, &funcs, this);
    loaded();
}

MediaPage::~MediaPage()
{
    if (player)
        player_free(player);
    else
        g_ptr_array_unref(list);
    if (video && plays > 0 && isVisible())
        keep_screen_on(false);
}

void MediaPage::makeLabels()
{
    about = new QWidget(screen);
    about->setAttribute(Qt::WA_TransparentForMouseEvents);
    about->setVisible(!video);
    auto *lines = new QVBoxLayout(about);
    cover = new QLabel;
    name = heading({}, 1.4);
    artist = heading({}, 1.1);
    album = text_label({}, true);
    lines->addStretch(2);
    for (QLabel *l : {cover, name, artist, album}) {
        l->setAlignment(Qt::AlignCenter);
        lines->addWidget(l);
    }
    lines->addStretch(3);

    spinner = new Spinner(36, screen);
    problem = text_label();
    problem->setParent(screen);
    problem->setAlignment(Qt::AlignCenter);
    problem->setTextInteractionFlags(Qt::TextSelectableByMouse);
    words = text_label();
    words->setParent(screen);
    words->setAlignment(Qt::AlignCenter);
    words->setAttribute(Qt::WA_TransparentForMouseEvents);
    words->hide();
    /* On top of a film, whatever the desktop's colours are. */
    words->setStyleSheet("background: rgba(0, 0, 0, 160); color: white; border-radius: 4px;"
                         " padding: 4px 10px;");
    if (video)
        problem->setStyleSheet("color: white;");
}

void MediaPage::makeControls(bool several)
{
    auto *both = new QWidget;
    auto *column = new QVBoxLayout(both);
    auto *gap = new QWidget;
    position = new PlaceSlider;
    position->setRange(0, 1000);
    position->setAccessibleName("Position");
    connect(position, &QSlider::actionTriggered, this, [this] {
        player_seek(player, position->sliderPosition() * (SECOND / 1000));
    });
    volume = new PlaceSlider;
    volume->setRange(0, 100);
    volume->setPageStep(5);
    volume->setSingleStep(5);
    volume->setValue(settings.volume);
    volume->setFixedWidth(12 * fontMetrics().averageCharWidth());
    volume->setAccessibleName("Volume");
    time = new QLabel;
    time->setContentsMargins(8, 0, 8, 0);
    count = small_label();
    count->setWordWrap(false);
    count->setContentsMargins(8, 0, 8, 0);
    gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    QAction *previous = act("previous", "Previous", "P Media_Previous",
                            [this] { player_next(player, -1); });
    QAction *next = act("next", "Next", "N Media_Next", [this] { player_next(player, 1); });
    start = act("pause", "Pause", "Space K Media_Play Toggle_Media_Play/Pause",
                [this] { play(); });
    sound = act("volume", "Sound on or off", "M", [this] { toggleSound(); });
    repeat = act("repeat", "Repeat", "R", [this] {
        settings.repeat = (settings.repeat + 1) % 3;
        settings_save();
        showRepeat();
    });
    choices = act("settings", "Speed, sound, subtitles", "", [this] { showChoices(); });
    act("", "Jump back", "Left", [this] { player_skip(player, -STEP_SECONDS * SECOND); });
    act("", "Jump ahead", "Right", [this] { player_skip(player, STEP_SECONDS * SECOND); });
    act("", "Louder", "Up", [this] { setVolume(settings.volume + 5); });
    act("", "Quieter", "Down", [this] { setVolume(settings.volume - 5); });
    if (several)
        bar->addAction(previous);
    bar->addAction(start);
    if (several)
        bar->addAction(next);
    bar->addWidget(time);
    bar->addWidget(gap);
    bar->addWidget(count);
    bar->addAction(sound);
    bar->addWidget(volume);
    bar->addActions({repeat, choices,
                     act("fullscreen", "Full screen", "F", [] { win->toggleFullScreen(); })});
    bar->finish();
    connect(volume, &QSlider::valueChanged, this, [this](int percent) {
        settings.volume = percent;
        settings_save();
        sound->setIcon(::icon(percent ? "volume" : "mute"));
        player_volume_changed(player);
    });
    sound->setIcon(::icon(settings.volume ? "volume" : "mute"));
    showRepeat();
    column->setContentsMargins(0, 8, 0, 0);
    column->setSpacing(0);
    auto *along = new QHBoxLayout;
    along->setContentsMargins(12, 0, 12, 0);
    along->addWidget(position);
    column->addLayout(along);
    column->addWidget(bar);
    setStage(screen, both, false);
}

/* ---- what the player tells ------------------------------------------------------------- */

static void set_text(QLabel *l, const QString &text)
{
    if (l->text() != text)
        l->setText(text);
    l->setVisible(!text.isEmpty());
}

void MediaPage::stateChanged()
{
    const PlayerState *s = player_state(player);
    set_text(name, s->title ? QString::fromUtf8(s->title) : title());
    set_text(artist, QString::fromUtf8(s->artist));
    set_text(album, QString::fromUtf8(s->album));
    set_text(problem, QString::fromUtf8(s->problem));
    set_text(time, take(format_clock(s->at, s->length)));
    if (words->text() != QString::fromUtf8(s->words) || waits != s->waits) {
        set_text(words, QString::fromUtf8(s->words));
        waits = s->waits;
        place();
    }
    spinner->setVisible(s->waits);
    position->setEnabled(s->length > 0);
    if (!position->isSliderDown()) {
        position->setRange(0, int(qMax(s->length, SECOND) / (SECOND / 1000)));
        position->setPageStep(10000);
        position->setSingleStep(STEP_SECONDS * 1000);
        position->setValue(int(s->at / (SECOND / 1000)));
    }
    if (plays == s->plays)
        return;
    plays = s->plays;
    start->setText(plays ? "Pause" : "Play");
    start->setIcon(::icon(plays ? "pause" : "play"));
    start->setToolTip(plays ? "Pause (Space)" : "Play (Space)");
    if (video && isVisible())
        keep_screen_on(plays);
    mayHide(plays && video);
}

void MediaPage::loaded()
{
    const guint n = player_count(player), at = player_state(player)->index;
    path = player_path(player);     /* this one is to be selected in the list afterwards */
    count->setText(n < 2 ? QString() : QStringLiteral("%1 of %2").arg(at + 1).arg(n));
    screen->setAccessibleName(title());
    cover->setPixmap(::icon("audio").pixmap(QSize(128, 128), devicePixelRatioF()));
    win->changed(this);
    stateChanged();
}

void MediaPage::coverFound(GBytes *image)
{
    const int side = int(280 * devicePixelRatioF());
    const QImage i = image_decode(image, 800);
    if (i.isNull())
        return;
    QPixmap p = QPixmap::fromImage(
        i.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    p.setDevicePixelRatio(devicePixelRatioF());
    cover->setPixmap(p);
}

/* ---- controls -------------------------------------------------------------------------- */

void MediaPage::toggleSound()
{
    static int before = 60;
    if (settings.volume)
        before = settings.volume;
    setVolume(settings.volume ? 0 : before);
}

void MediaPage::showRepeat()
{
    static const char *const tips[] = {"Repeats all", "Repeats this one",
                                       "Stops after the last one"};
    repeat->setIcon(::icon(settings.repeat == REPEAT_ONE ? "repeat-one" : "repeat"));
    repeat->setCheckable(true);
    repeat->setChecked(settings.repeat != REPEAT_OFF);
    repeat->setText(tips[settings.repeat]);
    repeat->setToolTip(QStringLiteral("%1 (R)").arg(tips[settings.repeat]));
}

void MediaPage::showChoices()
{
    static const char *const kinds[][2] = {
        {"speed", "Speed"}, {"audio", "Sound"}, {"text", "Subtitles"}};
    auto *m = new QMenu(this);
    m->setAttribute(Qt::WA_DeleteOnClose);
    for (const auto &k : kinds) {
        g_autoptr(GPtrArray) all = player_choices(player, k[0]);
        QMenu *sub = all->len ? m->addMenu(k[1]) : nullptr;
        for (guint i = 0; i < all->len; i++) {
            const auto *c = (const PlayerChoice *)all->pdata[i];
            QAction *a = sub->addAction(literal(QString::fromUtf8(c->label)));
            a->setCheckable(true);
            a->setChecked(c->chosen);
            connect(a, &QAction::triggered, this,
                    [this, what = k[0], id = QByteArray(c->id)] {
                        player_choose(player, what, id);
                    });
        }
    }
    const QWidget *b = bar->widgetForAction(choices);
    m->popup(b->mapToGlobal(QPoint(0, -m->sizeHint().height())));
}

/* What lies on top of the picture. */
void MediaPage::place()
{
    const QRect r = screen->rect();
    QFont f = words->font();
    f.setPixelSize(qMax(13, r.height() / 26));
    words->setFont(f);
    const int needed = words->fontMetrics().size(0, words->text()).width() + 24;
    words->setFixedWidth(qMin(r.width() - 40, needed));
    words->adjustSize();
    words->move((r.width() - words->width()) / 2, r.height() * 8 / 9 - words->height());
    spinner->move(r.center() - spinner->rect().center());
    problem->setGeometry(r.adjusted(30, 20, -30, -20));
    about->setGeometry(r);
}

void MediaPage::resizeEvent(QResizeEvent *e)
{
    StageViewer::resizeEvent(e);
    place();
}

void MediaPage::showEvent(QShowEvent *e)
{
    StageViewer::showEvent(e);
    if (!player)
        begin();
    else if (video && plays > 0)
        keep_screen_on(true);
}

/* It goes on, so that one can listen while doing something else. */
void MediaPage::hideEvent(QHideEvent *e)
{
    StageViewer::hideEvent(e);
    if (video && plays > 0)
        keep_screen_on(false);
}

Viewer *media_page(FolderPage *from, const char *path, bool video)
{
    return new MediaPage(from, path, video);
}
