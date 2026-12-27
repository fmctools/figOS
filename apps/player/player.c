// Player: what the phone plays (fig_phone.h): the title and the artist, previous, play or pause, next, and the phone's
// volume (the two buttons, or the crown). The phone tells no position, length, cover or volume level, so none is shown.
// Its tile: the track, previous and next, play or pause on the EdgeButton; a tap beside them opens the app.
#include "player.h"

#include <math.h>

enum { PREV, PLAY, NEXT, QUIETER, LOUDER, NBTN };
static const struct { float cx, cy, w, h; } BTN[NBTN] = {
    [PREV] = { FIG_REF_C - 138, 240, 120, 108 }, [PLAY] = { FIG_REF_C, 240, 132, 132 }, [NEXT] = { FIG_REF_C + 138, 240, 120, 108 },
    [QUIETER] = { FIG_REF_C - 52, 362, 88, 88 }, [LOUDER] = { FIG_REF_C + 52, 362, 88, 88 },
};
#define WANT_S 3                                            // the phone's answer to play or pause takes a moment
#define VOL_GAP_S 0.08                                      // a fast turn of the crown sends no more often than this
#define FLASH_S 0.15                                        // a button lit by the crown, or tapped on the tile

static fig_media_t m;
static bool have;                                           // the phone has something to control
static bool want;                                           // what play or pause asked for, shown until the phone says so
static double wantUntil, volAt, flashUntil;
static int down = -1, flash = -1;                           // the button under the finger; the one lit for a moment
static fig_spring_t shape;                                  // the middle button: 0 a circle (paused), 1 a rounded square (playing)

static bool playing(void) { return wantUntil > 0 ? want : m.playing; }

static void on_start(void) { fig_spring_init(&shape, 0, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.005f); }
static void on_frame(float dt)                              // (here, not in the screen's step: the tile shows it all too)
{
    have = fig_media_get(&m);                               // (read from the system once a second)
    if (!have || m.playing == want || fig_now() > wantUntil) wantUntil = 0;
    if (flash >= 0 && fig_now() > flashUntil) flash = -1;
    fig_spring_to(&shape, playing());
    fig_spring_step(&shape, dt);
}

static void draw_empty(const fig_xf_t *f, float a)          // (the empty state's layout: docs/patterns.md)
{
    const fig_theme_t *th = fig_theme();
    bool linked = fig_phone_linked();
    fig_circle(f, FIG_REF_C, 136, 36, th->primaryContainer, a);
    fig_icon(f, FIG_ICON_MUSIC_NOTE, FIG_REF_C, 136, FIG_ICON_SIZE_M, th->onPrimaryContainer, a);
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, linked ? "Nothing playing" : "No phone", f, FIG_REF_C, 196, th->onSurface, a);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, linked ? "Play something on your phone and control it here."
                                                          : "Connect your phone to control its music.", 340, 4, FIG_TEXT_CENTER),
              f, FIG_REF_C - 170, 238, th->onSurfaceVariant, a);
}

#define ARTIST_W 340.0f
/// The title (two lines of w px at most) with the artist under it, their middle at cy.
static void draw_track(const fig_xf_t *f, float a, float cy, float w)
{
    const fig_theme_t *th = fig_theme();
    // ponytail: a long title is cut after two lines; scroll it (a marquee in .draw_moving) if that isn't enough
    const char *title = m.title[0] ? m.title : playing() ? "Playing" : "Paused";
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_TITLE_MEDIUM, title, w, 2, FIG_TEXT_CENTER);
    float title_h = t ? t->box_h : 0, h = title_h + (m.artist[0] ? FIG_SPACE_XXS + FIG_TYPE_BODY_MEDIUM.line : 0), y = cy - h / 2;
    fig_layer(t, f, FIG_REF_C - w / 2, y, th->onSurface, a);
    if (m.artist[0])
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, m.artist, ARTIST_W, 1, FIG_TEXT_CENTER), f, FIG_REF_C - ARTIST_W / 2,
                  y + title_h + FIG_SPACE_XXS, th->onSurfaceVariant, a);
}
static void draw(const fig_xf_t *f, float a)
{
    if (!have) { draw_empty(f, a); return; }
    const fig_theme_t *th = fig_theme();
    draw_track(f, a, 112, 288);

    const int icon[NBTN] = { FIG_ICON_SKIP_PREVIOUS, playing() ? FIG_ICON_PAUSE : FIG_ICON_PLAY, FIG_ICON_SKIP_NEXT, FIG_ICON_VOLUME_DOWN, FIG_ICON_VOLUME_UP };
    for (int i = 0; i < NBTN; i++) {
        float w = BTN[i].w, bh = BTN[i].h, r = FIG_RADIUS_FULL(bh);
        if (i == PLAY) r = fminf(r, r + (FIG_RADIUS_M - r) * shape.value);
        fig_color_t c = i == PLAY ? th->primary : i < QUIETER ? th->primaryContainer : th->surfaceContainer;
        fig_color_t on = i == PLAY ? th->onPrimary : i < QUIETER ? th->onPrimaryContainer : th->onSurface;
        fig_rrect(f, BTN[i].cx - w / 2, BTN[i].cy - bh / 2, w, bh, r, c, a);
        if (i == down || i == flash) fig_rrect(f, BTN[i].cx - w / 2, BTN[i].cy - bh / 2, w, bh, r, on, a * FIG_STATE_PRESSED);
        fig_icon(f, icon[i], BTN[i].cx, BTN[i].cy, i < QUIETER ? FIG_ICON_SIZE_XL : FIG_ICON_SIZE_L, on, a);
    }
}

static int hit(float x, float y)
{
    for (int i = 0; have && i < NBTN; i++)
        if (fabsf(x - BTN[i].cx) <= fmaxf(BTN[i].w, FIG_TARGET_MIN) / 2 && fabsf(y - BTN[i].cy) <= fmaxf(BTN[i].h, FIG_TARGET_MIN) / 2) return i;
    return -1;
}
static void press(float x, float y, bool d) { down = d ? hit(x, y) : -1; }
static void send(fig_media_cmd_t cmd) { fig_sfx(fig_media_cmd(cmd) == FIG_OK ? FIG_SFX_CLICK : FIG_SFX_FAILURE); }
static void play_pause(void)
{
    bool on = !playing();
    send(on ? FIG_MEDIA_PLAY : FIG_MEDIA_PAUSE);
    want = on; wantUntil = fig_now() + WANT_S;              // (not sent: the phone went, and on_frame drops it)
}
static void tap(float x, float y)
{
    static const fig_media_cmd_t CMD[NBTN] = { [PREV] = FIG_MEDIA_PREVIOUS, [NEXT] = FIG_MEDIA_NEXT, [QUIETER] = FIG_MEDIA_VOLUME_DOWN, [LOUDER] = FIG_MEDIA_VOLUME_UP };
    int i = hit(x, y);
    if (i == PLAY) play_pause();
    else if (i >= 0) send(CMD[i]);
}
static bool rotary(int n)                                   // the phone's volume, a step a click
{
    if (!have) return false;
    if (fig_now() - volAt < VOL_GAP_S) return true;
    volAt = fig_now();
    if (fig_media_cmd(n > 0 ? FIG_MEDIA_VOLUME_UP : FIG_MEDIA_VOLUME_DOWN) != FIG_OK) return false;
    flash = n > 0 ? LOUDER : QUIETER;
    flashUntil = fig_now() + FLASH_S;
    return true;
}

static const fig_screen_t MAIN = { .name = "player", .app = &PLAYER_APP, .draw = draw,
                                   .press = press, .tap = tap, .rotary = rotary };

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

// ----- its tile (the standard layout: the OS draws the title and the EdgeButton) -----
#define SKIP_X 66.0f                                        // previous and next: their middles from the glass's, and their box
#define SKIP_Y 285.0f
#define SKIP_W 120.0f
#define SKIP_H FIG_TARGET_MIN
static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    if (!have) {
        fig_icon(f, FIG_ICON_MUSIC_NOTE, FIG_REF_C, 190, FIG_ICON_SIZE_XL, th->outline, a);
        fig_text_mid(&FIG_TYPE_TITLE_MEDIUM, fig_phone_linked() ? "Nothing playing" : "No phone", f, FIG_REF_C, 262, th->onSurfaceVariant, a);
        return;
    }
    draw_track(f, a, 168, 340);
    for (int i = PREV; i <= NEXT; i += NEXT - PREV) {
        float cx = FIG_REF_C + (i == PREV ? -SKIP_X : SKIP_X), r = FIG_RADIUS_FULL(SKIP_H);
        fig_rrect(f, cx - SKIP_W / 2, SKIP_Y - SKIP_H / 2, SKIP_W, SKIP_H, r, th->primaryContainer, a);
        if (i == flash) fig_rrect(f, cx - SKIP_W / 2, SKIP_Y - SKIP_H / 2, SKIP_W, SKIP_H, r, th->onPrimaryContainer, a * FIG_STATE_PRESSED);
        fig_icon(f, i == PREV ? FIG_ICON_SKIP_PREVIOUS : FIG_ICON_SKIP_NEXT, cx, SKIP_Y, FIG_ICON_SIZE_L, th->onPrimaryContainer, a);
    }
}
static const char *tile_button(int *icon) { *icon = playing() ? FIG_ICON_PAUSE : FIG_ICON_PLAY; return have ? "" : NULL; }   // (the icon alone)
static void tile_tap(float x, float y)
{
    if (have && fabsf(y - SKIP_Y) <= SKIP_H / 2 && fabsf(x - FIG_REF_C) <= SKIP_X + SKIP_W / 2) {
        flash = x < FIG_REF_C ? PREV : NEXT;                // (a tile isn't told of a finger down: lit as it's tapped)
        flashUntil = fig_now() + FLASH_S;
        send(flash == PREV ? FIG_MEDIA_PREVIOUS : FIG_MEDIA_NEXT);
        return;
    }
    fig_sfx(FIG_SFX_CLICK);
    fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120);
    on_open();
}
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap, .button = tile_button, .on_button = play_pause };

extern const fig_app_icon_t PLAYER_ICON;       // player_icon.c (tools/gen-app-icons.py, design/round-shell/icons/player.svg)
const fig_app_t PLAYER_APP = {
    .id = "player", .name = "Player", .icon = FIG_ICON_MUSIC_NOTE, .icon_image = &PLAYER_ICON, .seed = 0x8AD7A7,
    .needs = FIG_HW_PHONE, .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .tile = &TILE,
};
