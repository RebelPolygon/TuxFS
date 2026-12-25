/* TuxFS - watching films, listening to music.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * app/player.c does the playing. */
#include <string.h>

#include "app/play.h"
#include "ui.h"

#define HIDE_SECONDS    3
#define STEP_SECONDS    5

typedef struct {
    Viewer     base;
    bool       video;
    Player    *player;              /* NULL once stopped */
    int        plays;               /* as shown; -1: nothing yet */
    gint64     length;              /* likewise */
    guint      inhibit;
    Osd       *osd;
    GtkWidget *title, *count, *picture, *cover, *artist, *album, *words, *spinner;
    GtkWidget *play, *slider, *time, *volume, *mute, *repeat, *problem;
} MediaViewer;

/* ---- what the player tells ------------------------------------------------------------- */

static void keep_screen_on(MediaViewer *v, bool on)
{
    GtkApplication *app = GTK_APPLICATION(g_application_get_default());
    if (on && !v->inhibit) {
        v->inhibit = gtk_application_inhibit(app, main_window(),
                                             GTK_APPLICATION_INHIBIT_IDLE,
                                             "Playing a video");
    } else if (!on && v->inhibit) {
        gtk_application_uninhibit(app, v->inhibit);
        v->inhibit = 0;
    }
}

static void set_label(GtkWidget *l, const char *text)
{
    if (strcmp(gtk_label_get_text(GTK_LABEL(l)), text ? text : ""))
        gtk_label_set_text(GTK_LABEL(l), text ? text : "");
    gtk_widget_set_visible(l, text && *text);
}

static void show_playing(MediaViewer *v, bool plays)
{
    GtkWidget *icon = gtk_button_get_child(GTK_BUTTON(v->play));
    const char *what = plays ? "Pause" : "Play";
    if (v->plays == plays)
        return;
    v->plays = plays;
    gtk_image_set_from_icon_name(GTK_IMAGE(icon), plays ? ICON("pause") : ICON("play"));
    gtk_widget_set_tooltip_text(v->play, what);
    name_widget(v->play, what);
    keep_screen_on(v, plays && v->video);
    osd_set_hiding(v->osd, plays && v->video);
}

static void player_changed(gpointer data)
{
    MediaViewer *v = data;
    const PlayerState *s = player_state(v->player);
    g_autofree char *name = display_name(vault_path_name(player_path(v->player)));
    g_autofree char *time = format_clock(s->at, s->length);
    set_label(v->title, s->title ? s->title : name);
    set_label(v->artist, s->artist);
    set_label(v->album, s->album);
    set_label(v->words, s->words);
    set_label(v->problem, s->problem);
    set_label(v->time, time);
    gtk_widget_set_visible(v->spinner, s->waits);
    if (v->length != s->length)
        gtk_range_set_range(GTK_RANGE(v->slider), 0,
                            s->length > 0 ? (double)s->length / SECOND : 1);
    v->length = s->length;
    gtk_range_set_value(GTK_RANGE(v->slider), (double)s->at / SECOND);
    show_playing(v, s->plays);
}

static void player_loaded(gpointer data)
{
    MediaViewer *v = data;
    const guint n = player_count(v->player);
    g_autofree char *name = display_name(vault_path_name(player_path(v->player)));
    g_autofree char *count = g_strdup_printf("%u of %u", player_state(v->player)->index + 1, n);
    /* This is the one to be selected in the list afterwards. */
    g_free(v->base.path);
    v->base.path = g_strdup(player_path(v->player));
    name_widget(v->picture, name);
    set_label(v->count, n > 1 ? count : NULL);
    gtk_image_set_from_icon_name(GTK_IMAGE(v->cover), ICON("audio"));
    gtk_image_set_pixel_size(GTK_IMAGE(v->cover), 128);
    gtk_widget_remove_css_class(v->cover, "art");
    player_changed(v);
}

static void player_picture(GBytes *pixels, int w, int h, gpointer data)
{
    MediaViewer *v = data;
    g_autoptr(GdkTexture) t =
        pixels ? gdk_memory_texture_new(w, h, GDK_MEMORY_B8G8R8A8_PREMULTIPLIED, pixels,
                                        (gsize)w * 4) : NULL;
    gtk_picture_set_paintable(GTK_PICTURE(v->picture), t ? GDK_PAINTABLE(t) : NULL);
}

static void player_cover(GBytes *image, gpointer data)
{
    MediaViewer *v = data;
    g_autoptr(GdkPixbuf) p = image_decode(image, 800, NULL);
    if (!p)
        return;
    g_autoptr(GdkTexture) t = gdk_texture_new_for_pixbuf(p);
    gtk_image_set_from_paintable(GTK_IMAGE(v->cover), GDK_PAINTABLE(t));
    gtk_image_set_pixel_size(GTK_IMAGE(v->cover), 280);
    gtk_widget_add_css_class(v->cover, "art");
}

/* ---- controls --------------------------------------------------------------------------- */

static gboolean slider_moved(GtkRange *r, GtkScrollType type, double value,
                             gpointer data)
{
    MediaViewer *v = data;
    if (v->player)
        player_seek(v->player, (gint64)(value * SECOND));
    return TRUE;
}

static void show_volume(MediaViewer *v)
{
    gtk_image_set_from_icon_name(GTK_IMAGE(gtk_button_get_child(GTK_BUTTON(v->mute))),
                                 settings.volume ? ICON("volume") : ICON("mute"));
}

static void volume_moved(GtkRange *r, gpointer data)
{
    MediaViewer *v = data;
    settings.volume = (int)gtk_range_get_value(r);
    settings_save();
    show_volume(v);
    if (v->player)
        player_volume_changed(v->player);
}

/* ---- choices: speed, sound, subtitles ---------------------------------------------------- */

static void choice_made(GSimpleAction *a, GVariant *param, gpointer data)
{
    MediaViewer *v = data;
    if (v->player)
        player_choose(v->player, g_action_get_name(G_ACTION(a)),
                      g_variant_get_string(param, NULL));
    g_simple_action_set_state(a, param);
}

/* The menu is made anew each time it opens, and what it says is chosen, too. */
static GMenuModel *choices(gpointer data)
{
    static const struct {
        const char *name, *label;
    } kinds[] = {{"speed", "Speed"}, {"audio", "Sound"}, {"text", "Subtitles"}};
    MediaViewer *v = data;
    GMenu *m = g_menu_new();
    g_autoptr(GSimpleActionGroup) group = g_simple_action_group_new();
    for (guint i = 0; v->player && i < G_N_ELEMENTS(kinds); i++) {
        g_autoptr(GPtrArray) all = player_choices(v->player, kinds[i].name);
        g_autoptr(GMenu) sub = g_menu_new();
        const char *chosen = "";
        g_autofree char *action = g_strconcat("m.", kinds[i].name, NULL);
        for (guint k = 0; k < all->len; k++) {
            const PlayerChoice *c = all->pdata[k];
            g_autoptr(GMenuItem) item = g_menu_item_new(c->label, NULL);
            g_menu_item_set_action_and_target(item, action, "s", c->id);
            g_menu_append_item(sub, item);
            chosen = c->chosen ? c->id : chosen;
        }
        if (all->len)
            g_menu_append_submenu(m, kinds[i].label, G_MENU_MODEL(sub));
        g_autoptr(GSimpleAction) a = g_simple_action_new_stateful(
            kinds[i].name, G_VARIANT_TYPE_STRING, g_variant_new_string(chosen));
        g_signal_connect(a, "activate", G_CALLBACK(choice_made), v);
        g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(a));
    }
    gtk_widget_insert_action_group(v->base.page, "m", G_ACTION_GROUP(group));
    return G_MENU_MODEL(m);
}

/* ---- the page ------------------------------------------------------------------------- */

static void show_repeat(MediaViewer *v)
{
    static const char *const icons[] = {ICON("repeat"), ICON("repeat-one"),
                                        ICON("repeat")};
    static const char *const tips[] = {"Repeats all", "Repeats this one",
                                       "Stops after the last one"};
    GtkWidget *icon = gtk_button_get_child(GTK_BUTTON(v->repeat));
    gtk_image_set_from_icon_name(GTK_IMAGE(icon), icons[settings.repeat]);
    gtk_widget_set_opacity(icon, settings.repeat == REPEAT_OFF ? 0.4 : 1);
    gtk_widget_set_tooltip_text(v->repeat, tips[settings.repeat]);
    name_widget(v->repeat, tips[settings.repeat]);
}

static void media_act(MediaViewer *v, const char *what)
{
    if (!v->player)
        return;
#define IS(name) g_str_equal(what, name)
    if (IS("leave"))
        viewer_leave(&v->base);
    else if (IS("play"))
        player_play(v->player, !player_state(v->player)->plays);
    else if (IS("previous"))
        player_next(v->player, -1);
    else if (IS("next"))
        player_next(v->player, 1);
    else if (IS("step-back"))
        player_skip(v->player, -STEP_SECONDS * SECOND);
    else if (IS("step-forward"))
        player_skip(v->player, STEP_SECONDS * SECOND);
    else if (IS("louder"))
        gtk_range_set_value(GTK_RANGE(v->volume), settings.volume + 5);
    else if (IS("quieter"))
        gtk_range_set_value(GTK_RANGE(v->volume), settings.volume - 5);
    else if (IS("mute")) {
        static int before = 60;
        if (settings.volume)
            before = settings.volume;
        gtk_range_set_value(GTK_RANGE(v->volume), settings.volume ? 0 : before);
    } else if (IS("repeat")) {
        settings.repeat = (settings.repeat + 1) % 3;
        settings_save();
        show_repeat(v);
    } else if (IS("fullscreen"))
        main_window_toggle_fullscreen();
#undef IS
    osd_wake(v->osd);
}

static void clicked(GtkWidget *b, gpointer data)
{
    media_act(data, g_object_get_data(G_OBJECT(b), "act"));
}

static GtkWidget *act_button(MediaViewer *v, const char *icon, const char *tip,
                             const char *act)
{
    GtkWidget *b = viewer_button(icon, tip);
    g_object_set_data(G_OBJECT(b), "act", (gpointer)act);
    g_signal_connect(b, "clicked", G_CALLBACK(clicked), v);
    return b;
}

static void picture_clicked(GtkGestureClick *g, int n, double x, double y,
                            gpointer data)
{
    MediaViewer *v = data;
    media_act(v, "play");
    if (n == 2)                     /* the first click paused, the second went on */
        media_act(v, "fullscreen");
}

static bool media_key(Viewer *base, guint key, GdkModifierType state)
{
    static const struct {
        guint       key;
        const char *act;
    } keys[] = {
        {GDK_KEY_space, "play"}, {GDK_KEY_k, "play"}, {GDK_KEY_AudioPlay, "play"},
        {GDK_KEY_Left, "step-back"}, {GDK_KEY_Right, "step-forward"},
        {GDK_KEY_Up, "louder"}, {GDK_KEY_Down, "quieter"}, {GDK_KEY_m, "mute"},
        {GDK_KEY_n, "next"}, {GDK_KEY_AudioNext, "next"},
        {GDK_KEY_p, "previous"}, {GDK_KEY_AudioPrev, "previous"},
        {GDK_KEY_r, "repeat"}, {GDK_KEY_f, "fullscreen"}, {GDK_KEY_F11, "fullscreen"}};
    if (key == GDK_KEY_Tab || key == GDK_KEY_ISO_Left_Tab)
        osd_wake(((MediaViewer *)base)->osd);
    if (is_button_key(key, state))
        return false;
    for (guint i = 0; !state && i < G_N_ELEMENTS(keys); i++)
        if (key == keys[i].key) {
            media_act((MediaViewer *)base, keys[i].act);
            return true;
        }
    if (key == GDK_KEY_Escape && !state) {
        media_act((MediaViewer *)base,
                  main_window_is_fullscreen() ? "fullscreen" : "leave");
        return true;
    }
    return false;
}

static void media_stop(Viewer *base)
{
    MediaViewer *v = (MediaViewer *)base;
    g_clear_pointer(&v->player, player_free);
    keep_screen_on(v, false);
}

static void media_free(Viewer *base)
{
    MediaViewer *v = (MediaViewer *)base;
    osd_free(v->osd);
    g_free(v);
}

static GtkWidget *control_bar(MediaViewer *v, bool several)
{
    GtkWidget *bar = vbox(0), *line = hbox(2);
    v->slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 1);
    gtk_scale_set_draw_value(GTK_SCALE(v->slider), FALSE);
    gtk_widget_set_focusable(v->slider, FALSE);
    name_widget(v->slider, "Position");
    g_signal_connect(v->slider, "change-value", G_CALLBACK(slider_moved), v);
    v->play = act_button(v, ICON("pause"), "Pause", "play");
    v->time = label_new("", "numeric");
    gtk_widget_set_margin_start(v->time, 8);
    gtk_widget_set_hexpand(v->time, TRUE);
    v->mute = act_button(v, ICON("volume"), "Sound on or off (M)", "mute");
    show_volume(v);
    v->volume = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 5);
    gtk_scale_set_draw_value(GTK_SCALE(v->volume), FALSE);
    gtk_range_set_value(GTK_RANGE(v->volume), settings.volume);
    gtk_widget_set_size_request(v->volume, 96, -1);
    gtk_widget_set_focusable(v->volume, FALSE);
    name_widget(v->volume, "Volume");
    main_window_if_roomy(v->volume);
    g_signal_connect(v->volume, "value-changed", G_CALLBACK(volume_moved), v);
    v->repeat = act_button(v, ICON("repeat"), "", "repeat");
    show_repeat(v);
    if (several)
        gtk_box_append(GTK_BOX(line), act_button(v, ICON("previous"), "Previous (P)", "previous"));
    gtk_box_append(GTK_BOX(line), v->play);
    if (several)
        gtk_box_append(GTK_BOX(line), act_button(v, ICON("next"), "Next (N)", "next"));
    box_add(line, v->time, v->mute, v->volume, v->repeat,
            live_menu_button(ICON("settings"), "Speed, sound, subtitles", choices, v),
            act_button(v, ICON("fullscreen"), "Full screen (F)", "fullscreen"), NULL);
    gtk_widget_add_css_class(bar, "osd-bar");
    box_add(bar, v->slider, line, NULL);
    return bar;
}

Viewer *media_viewer_new(Explorer *ex, const char *path, bool video)
{
    static const PlayerFuncs funcs = {player_changed, player_loaded, player_picture,
                                      player_cover};
    GPtrArray *files = explorer_playlist(ex, video ? FILE_VIDEO : FILE_AUDIO);
    guint at;
    MediaViewer *v = g_new0(MediaViewer, 1);
    GtkWidget *overlay = gtk_overlay_new(), *middle = vbox(6), *names = vbox(0), *end;
    viewer_base_init(&v->base, ex, path);
    v->base.key = media_key;
    v->base.early_keys = true;
    v->base.stop = media_stop;
    v->base.free = media_free;
    v->base.page = overlay;
    v->video = video;
    v->plays = -1;
    if (!g_ptr_array_find_with_equal_func(files, path, g_str_equal, &at)) {
        at = files->len;            /* opened "as" something */
        g_ptr_array_add(files, g_strdup(path));
    }
    v->player = player_new(v->base.vault, files, at, video, &funcs, v);

    gtk_widget_add_css_class(overlay, "stage");
    v->picture = gtk_picture_new();
    gtk_widget_set_hexpand(v->picture, TRUE);
    gtk_widget_set_vexpand(v->picture, TRUE);
    gtk_widget_set_focusable(v->picture, TRUE);
    v->base.content = v->picture;
    gtk_overlay_set_child(GTK_OVERLAY(overlay), v->picture);
    GtkGesture *click = gtk_gesture_click_new();
    g_signal_connect(click, "pressed", G_CALLBACK(picture_clicked), v);
    gtk_widget_add_controller(v->picture, GTK_EVENT_CONTROLLER(click));

    /* Shown instead of pictures while music plays. */
    v->cover = icon_new(ICON("audio"), 128);
    v->artist = label_new("", "title-2");
    v->album = label_new("", "dim");
    gtk_widget_set_margin_top(v->artist, 14);
    gtk_label_set_xalign(GTK_LABEL(v->artist), 0.5);
    gtk_label_set_xalign(GTK_LABEL(v->album), 0.5);
    box_add(middle, v->cover, v->artist, v->album, NULL);
    gtk_widget_set_halign(middle, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(middle, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_bottom(middle, 60);
    gtk_widget_set_visible(middle, !video);
    gtk_widget_set_can_target(middle, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), middle);

    v->spinner = gtk_spinner_new();
    gtk_spinner_start(GTK_SPINNER(v->spinner));
    gtk_widget_set_size_request(v->spinner, 36, 36);
    gtk_widget_set_halign(v->spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->spinner, GTK_ALIGN_CENTER);
    gtk_widget_set_can_target(v->spinner, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->spinner);
    v->problem = wrapped_label("", NULL);
    gtk_label_set_justify(GTK_LABEL(v->problem), GTK_JUSTIFY_CENTER);
    gtk_label_set_selectable(GTK_LABEL(v->problem), TRUE);
    gtk_widget_set_focusable(v->problem, FALSE);
    gtk_widget_set_halign(v->problem, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(v->problem, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->problem);
    v->words = gtk_label_new("");
    gtk_widget_add_css_class(v->words, "subtitles");
    gtk_label_set_justify(GTK_LABEL(v->words), GTK_JUSTIFY_CENTER);
    gtk_label_set_wrap(GTK_LABEL(v->words), TRUE);
    gtk_widget_set_valign(v->words, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(v->words, 96);
    gtk_widget_set_can_target(v->words, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), v->words);

    v->title = label_new("", "heading");
    v->count = label_new("", "caption");
    gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_start(names, 6);
    box_add(names, v->title, v->count, NULL);
    GtkWidget *bar = toolbar_new(act_button(v, ICON("back"), "Back to the files", "leave"),
                                 names, &end);
    v->osd = osd_new(GTK_OVERLAY(overlay), HIDE_SECONDS);
    osd_add(v->osd, bar, GTK_ALIGN_FILL, GTK_ALIGN_START);
    osd_add(v->osd, control_bar(v, files->len > 1), GTK_ALIGN_FILL, GTK_ALIGN_END);
    player_loaded(v);
    return &v->base;
}
