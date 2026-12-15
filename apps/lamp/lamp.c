// Lamp: the device as a light. Made for the CrowPanel's knob and its five LEDs (fig_hw.h), and it works by touch on
// any board (a board with no LEDs gets the screen's own disc as the light).
//
//   Colour      the knob turns round a ring of 24 hues and three whites on the rim (a tap on the ring picks one)
//   Brightness  the knob sets the level, ten steps; the ring fills
//   Effect      Steady, Breathe, Candle, Rainbow, Comet: the OS animates them on the LEDs (fig_leds_lamp), so the light
//               keeps going with the screen off and while other apps are in front
//
// Holding the knob (or a tap on the mode's name) goes from one to the next; a tap in the middle turns the lamp on and
// off. While the colour ring turns (the knob in Colour, or a finger round the ring) Lamp owns the lights: an arc of the
// chosen colour follows the marker round the five (fig_leds_begin, fig_leds_arc), and 0.8 s after the turn stops it lets
// go (fig_leds_set(NULL)) and all five show the lamp again. The colour, brightness and effect are kept in the settings; on is not: after a restart the lamp is off until
// it's turned on again (a light coming back by itself, flickering green with the screen off, 2026-11-10).
#include "lamp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define C 233.0f
#define PI_F 3.14159265f
#define NHUE 27                                 // 24 hues, then warm, neutral and cool white
#define RING_R 196.0f
#define RING_W 26.0f
#define DISC_R 92.0f

enum { M_COLOUR, M_LEVEL, M_EFFECT, M_COUNT };
static const char *const MODE_NAME[M_COUNT] = { "Colour", "Brightness", "Effect" };
static const char *const FX_NAME[] = { "Steady", "Breathe", "Candle", "Rainbow", "Comet" };
#define NFX 5

static int hue = 2, level = 7, fx = FIG_LEDS_STEADY, mode = M_COLOUR;   // level 1…10
static bool on = true, loaded;
static float t;                                 // the effect's clock (the disc shows it as the LEDs do)
static fig_spring_t markA, discK, modeA;
static void next_mode(void);        // the marker's angle (degrees), the disc's press, the label's fade

// the ring on the lights while it turns
#define RING_HOLD 0.8f                          // s after the last move before the lamp shows again
#define ARC_HALF 0.63f                          // the arc's half-width: half a light's spacing (72° / 2)
static float ringT = 99, shownA;                // since the ring last moved; the arc's angle (radians clockwise from 12)
static bool owning;                             // the lights are the arc's (else the lamp's)
static const fig_screen_t MAIN;

/// The colour of entry i at full strength.
static void entry_rgb(int i, float *r, float *g, float *b)
{
    if (i >= 24) {                               // the whites: warm, neutral, cool
        static const float W[3][3] = { { 1, 0.72f, 0.42f }, { 1, 0.93f, 0.84f }, { 0.78f, 0.88f, 1 } };
        *r = W[i - 24][0]; *g = W[i - 24][1]; *b = W[i - 24][2];
        return;
    }
    float h = i / 24.0f * 6, f = h - floorf(h);
    switch ((int)h % 6) {
    case 0: *r = 1; *g = f; *b = 0; break;
    case 1: *r = 1 - f; *g = 1; *b = 0; break;
    case 2: *r = 0; *g = 1; *b = f; break;
    case 3: *r = 0; *g = 1 - f; *b = 1; break;
    case 4: *r = f; *g = 0; *b = 1; break;
    default: *r = 1; *g = 0; *b = 1 - f; break;
    }
}
static uint32_t entry_hex(int i)
{
    float r, g, b;
    entry_rgb(i, &r, &g, &b);
    return (uint32_t)(r * 255) << 16 | (uint32_t)(g * 255) << 8 | (uint32_t)(b * 255);
}
/// The ring's angle (degrees clockwise from 12 o'clock) of entry i.
static float entry_deg(int i) { return i * 360.0f / NHUE; }

static void save(void)
{
    char v[8];
    snprintf(v, sizeof v, "%d", hue); fig_settings_set(&LAMP_APP, "hue", v);
    snprintf(v, sizeof v, "%d", level); fig_settings_set(&LAMP_APP, "level", v);
    snprintf(v, sizeof v, "%d", fx); fig_settings_set(&LAMP_APP, "fx", v);
    fig_settings_set(&LAMP_APP, "on", on ? "1" : "0");
}

static void load(void)
{
    if (loaded) return;
    loaded = true;
    char v[8];
    if (fig_settings_get(&LAMP_APP, "hue", v, sizeof v)) hue = abs(atoi(v)) % NHUE;
    if (fig_settings_get(&LAMP_APP, "level", v, sizeof v)) { level = atoi(v); level = level < 1 ? 1 : level > 10 ? 10 : level; }
    if (fig_settings_get(&LAMP_APP, "fx", v, sizeof v)) fx = abs(atoi(v)) % NFX;
    on = false;                                  // off until it's turned on (not kept across a restart)
    fig_spring_init(&markA, entry_deg(hue), FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.05f);
    fig_spring_init(&discK, 1, FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL, 0.001f);
    fig_spring_init(&modeA, 1, FIG_SPRING_WEAR_FAST_EFFECTS, 0.002f);
}

/// The light to the LEDs (the OS keeps it and animates the effect).
static void apply(void)
{
    fig_leds_lamp(&LAMP_APP, entry_hex(hue), on ? level / 10.0f : 0, (fig_leds_effect_t)fx);
}

static void set_hue(int h)
{
    int was = hue;
    hue = ((h % NHUE) + NHUE) % NHUE;
    // the marker takes the short way round
    float d = entry_deg(hue) - entry_deg(was);
    if (d > 180) d -= 360;
    if (d < -180) d += 360;
    fig_spring_to(&markA, markA.target + d);
    on = true;
    apply(); save();
    if (!owning && fig_leds_count() > 0) { owning = true; shownA = markA.value * PI_F / 180; }
    ringT = 0;
}

/// Each frame: the arc follows the marker while the ring turns, then hands back to the lamp.
static void on_frame(float dt)
{
    ringT += dt;
    if (!owning) return;
    if (ringT >= RING_HOLD || fig_nav_top() != &MAIN) { owning = false; fig_leds_set(&LAMP_APP, NULL, 0); return; }
    shownA = fig_leds_glide(shownA, markA.value * PI_F / 180, dt);
    fig_leds_begin(&LAMP_APP);
    fig_leds_arc(&LAMP_APP, shownA, ARC_HALF, entry_hex(hue), 1);
}

// ----- the screen -----

static void enter(void) { load(); apply(); }

static void step(float dt)
{
    t += dt;
    fig_spring_step(&markA, dt);
    fig_spring_step(&discK, dt);
    fig_spring_step(&modeA, dt);
}

/// The disc's colour now: the lamp as the LEDs show it (their effect, roughly), or the surface when it's off.
static fig_color_t disc_colour(float *k_out)
{
    float r, g, b, k = level / 10.0f;
    entry_rgb(hue, &r, &g, &b);
    switch (fx) {
    case FIG_LEDS_BREATHE: k *= 0.25f + 0.75f * (0.5f - 0.5f * cosf(t * 2 * PI_F / 4.5f)); break;
    case FIG_LEDS_CANDLE: k *= 0.72f + 0.28f * (0.55f * sinf(t * 2.1f) + 0.3f * sinf(t * 5.3f) + 0.15f * sinf(t * 13.7f)); break;
    case FIG_LEDS_RAINBOW: entry_rgb((int)(t * 0.08f * 24) % 24, &r, &g, &b); break;
    case FIG_LEDS_COMET: k *= 0.55f + 0.45f * sinf(t * 2.2f * PI_F / 2.5f); break;
    default: break;
    }
    // a light at a low level still reads as its colour on the screen: a floor of 35 %
    float v = 0.5f + 0.5f * k;                             // (never so dark it reads as a tinted grey)
    *k_out = k;
    return fig_rgb(r * v, g * v, b * v);
}

static void draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    // the ring: every entry a dot of its colour round the rim (a dot is a small shape: cheap to draw); in Brightness
    // the dots past the level dim, in Effect all of them
    for (int i = 0; i < NHUE; i++) {
        float r, g, b;
        entry_rgb(i, &r, &g, &b);
        float dim = mode == M_COLOUR ? 0.85f : mode == M_LEVEL ? (i < (level * NHUE + 9) / 10 ? 0.85f : 0.12f) : 0.3f;
        float ang = i * 2 * PI_F / NHUE - PI_F / 2;
        fig_circle(f, C + RING_R * cosf(ang), C + RING_R * sinf(ang), RING_W * 0.42f, fig_rgb(r * dim, g * dim, b * dim), a);
    }
    // the marker: a ring round the chosen entry
    float ang = markA.value * PI_F / 180 - PI_F / 2;
    float mx = C + RING_R * cosf(ang), my = C + RING_R * sinf(ang);
    fig_circle(f, mx, my, RING_W * 0.95f, th->onSurface, a);
    float r, g, b;
    entry_rgb(hue, &r, &g, &b);
    fig_circle(f, mx, my, RING_W * 0.62f, fig_rgb(r, g, b), a);
    // what the knob does now, and its value
    char val[24];
    static const char *const NAME[NHUE] = { "Red", "Scarlet", "Orange", "Amber", "Yellow", "Lime", "Chartreuse", "Green",
        "Green", "Emerald", "Spring", "Mint", "Cyan", "Sky", "Azure", "Blue", "Blue", "Indigo", "Violet", "Purple",
        "Magenta", "Fuchsia", "Pink", "Rose", "Warm white", "White", "Cool white" };
    if (mode == M_COLOUR) snprintf(val, sizeof val, "%s", NAME[hue]);
    else if (mode == M_LEVEL) snprintf(val, sizeof val, "%d %%", level * 10);
    else snprintf(val, sizeof val, "%s", FX_NAME[fx]);
    float la = a * modeA.value;
    fig_text_c(&FIG_TYPE_TITLE_SMALL, MODE_NAME[mode], f, C, 86, th->onSurfaceVariant, la);
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, on ? val : "Off", f, C, 344, th->onSurface, la);
}

/// The disc, the light itself (off: a dark disc with the power icon): the screen's moving part, so an effect's
/// changes send only its box, and at 10 steps a second (draw_moving, moving_box).
static void draw_disc(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    float k, s = discK.value, keep = t;
    t = floorf(t * 5) / 5;                               // (the effect in fifths of a second: a light that changes
    fig_color_t dc = disc_colour(&k);                    //  five times a second is sent five times, not fifty)
    t = keep;
    if (on) {
        fig_circle(f, C, C, DISC_R * s, dc, a);
        fig_icon(f, FIG_ICON_POWER, C, C, 44 * s, th->surfaceContainerLow, a * 0.55f);
    } else {
        fig_circle(f, C, C, DISC_R * s, th->surfaceContainer, a);
        fig_icon(f, FIG_ICON_POWER, C, C, 44 * s, th->onSurfaceVariant, a);
    }
}
static bool disc_box(int b[4]) { b[0] = (int)(C - DISC_R - 3); b[1] = (int)(C - DISC_R - 3); b[2] = (int)(C + DISC_R + 4); b[3] = (int)(C + DISC_R + 4); return true; }

static float downX, downY;
static bool ringDrag;
static bool on_ring(float x, float y) { float d = hypotf(x - C, y - C); return d > RING_R - 48 && d < RING_R + 48; }
/// The entry under (x, y) on the ring.
static int ring_entry(float x, float y)
{
    float deg = atan2f(x - C, -(y - C)) * 180 / PI_F;
    if (deg < 0) deg += 360;
    return (int)roundf(deg / (360.0f / NHUE)) % NHUE;
}

static void press(float x, float y, bool down)
{
    if (down) { downX = x; downY = y; }
    bool inDisc = hypotf(x - C, y - C) < DISC_R;
    fig_spring_to(&discK, down && inDisc ? 0.94f : 1);
}

static void tap(float x, float y)
{
    float d = hypotf(x - C, y - C);
    if (fabsf(x - C) < 110 && ((y > 62 && y < 118) || (y > 330 && y < 390))) { next_mode(); return; }   // the mode's name or value
    if (d < DISC_R + 8) { on = !on; fig_sfx(FIG_SFX_CLICK); apply(); save(); return; }
    if (d > RING_R - 48 && d < RING_R + 48) {    // the ring: that entry, and Colour again
        fig_sfx(FIG_SFX_CLICK);
        mode = M_COLOUR;
        set_hue(ring_entry(x, y));
    }
}

/// A finger round the ring turns it, entry by entry, as the knob does (and Colour again).
static bool drag(int phase, int axis, float dx, float dy, float v)
{
    if (phase == FIG_DRAG_BEGIN) {
        ringDrag = on_ring(downX, downY);
        if (!ringDrag) return false;
        mode = M_COLOUR;
    }
    if (!ringDrag) return false;
    int e = ring_entry(downX + dx, downY + dy);
    if (e != hue) { set_hue(e); fig_sfx(FIG_SFX_CLICK); }
    else ringT = 0;                              // (held on the ring: still turning)
    if (phase == FIG_DRAG_END) ringDrag = false;
    return true;
}
static bool claim(float x, float y) { return on_ring(x, y); }

static bool rotary(int d)
{
    if (mode == M_COLOUR) { set_hue(hue + d); fig_sfx(FIG_SFX_CLICK); fig_rotary_colour(entry_hex(hue)); return true; }
    if (mode == M_LEVEL) {
        int l = level + fig_rotary_for(d, 10);
        l = l < 1 ? 1 : l > 10 ? 10 : l;                 // (a fast turn's steps stop at the end)
        if (l == level) return false;
        level = l; on = true;
        fig_rotary_level(level / 10.0f);
        fig_rotary_colour(entry_hex(hue));
        apply(); save(); fig_sfx(FIG_SFX_CLICK);
        return true;
    }
    fx = ((fx + fig_rotary_for(d, NFX)) % NFX + NFX) % NFX;
    on = true;
    apply(); save(); fig_sfx(FIG_SFX_CLICK);
    return true;
}

static const fig_screen_t MAIN = { .name = "lamp", .app = &LAMP_APP, .enter = enter, .step = step, .draw = draw,
                                   .draw_moving = draw_disc, .moving_box = disc_box,
                                   .press = press, .tap = tap, .drag = drag, .swipe_claim = claim, .rotary = rotary };

/// The next mode: what the knob does (a hold of the knob, or a tap on the mode's name).
static void next_mode(void)
{
    mode = (mode + 1) % M_COUNT;
    fig_spring_snap(&modeA, 0.2f);
    fig_spring_to(&modeA, 1);
    fig_sfx(FIG_SFX_CLICK);
}

/// The top button (the knob) held while the lamp shows: the next mode. (Its press is home on a knob board; on a board
/// with buttons the top button's press does the same.)
static bool on_hold(int ev)
{
    if (fig_nav_top() != &MAIN) return false;
    if (ev == FIG_HOLD_DOWN) next_mode();
    return true;
}
static bool top_press(void) { if (fig_nav_top() != &MAIN) return false; next_mode(); return true; }

static void on_start(void) { load(); apply(); }
static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);               // already open underneath: start again from the face, not a second copy
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

extern const fig_app_icon_t LAMP_ICON;   // lamp_icon.c (tools/gen-app-icons.py, design/round-shell/icons/lamp.svg)
const fig_app_t LAMP_APP = { .icon_image = &LAMP_ICON,
    .needs = FIG_HW_LEDS,                       // the CrowPanel: its five LEDs are the light
    .id = "lamp", .name = "Lamp", .icon = FIG_ICON_LIGHT_MODE, .seed = 0xF3AE07,
    .on_start = on_start, .on_open = on_open, .on_frame = on_frame, .on_top_press = top_press, .on_hold = on_hold,
};
