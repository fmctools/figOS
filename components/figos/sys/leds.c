// The lights (fig_hw.h; design/os/leds.md, design/os/crowpanel.md): the CrowPanel's five WS2812s, round the edge of the
// glass, 72° apart (fig_leds_angle: measured). They are a ring, not a row: whatever moves on them is a place on the
// ring, composed in physical light and encoded once (the board sends v^2.2). The OS owns them; one story:
//
//   Quiet means off. With nothing happening they're off, the screen on or off. They're the screen's edge: their
//   brightness follows the screen's (Settings, quick settings) and dims with it. With the screen off only what needs
//   you shows: an alarm (it pulses until you act) and notifications that came while it was off (one light at 6
//   o'clock, very dim and still: never breathing). A lamp shows only because the user turned it on.
//   Nothing for a press or a touch. (Minimal, 2026-11-10: when it's quiet, nothing is lit.)
//   One colour at a time: the colour of what you're looking at (the app's; a warm white for the system's screens), or
//   of what you're choosing (in the launcher, the app in focus).
//   The knob shows where you are, not that you moved: a light at your place on the gauge (a list's, the app in
//   focus), the gauge filled for a value it sets (a slider, brightness), or with no place a light that moves one light
//   round per detent the way the knob turned; it glides, never jumps, and two lights sharing it never dip; steady
//   while you turn, gone 1.5 s after. A finger changing a toolkit control or scrolling a list gives the same light
//   (rotary.c, fig__touch_*: design/os/leds.md section 8); taps, toggles, buttons and dialogs give none.
//   The gauge: clockwise from 8 o'clock round the top to 4 o'clock (gauge_setup: the lights nearest 7 and 5 o'clock),
//   its gap at the bottom as on a dial, so the start and the end are each one light alone.
//   Events are one soft pulse: a notification while the screen is on, a moment in a game (fig_leds_flash).
//   An app that sets its lights (fig_leds_set, or its picture: fig_leds_begin, _point, _arc) owns them while in front:
//   nothing of the OS's under or over them but its flashes and alarms.
//
// Settings › Lights: Off, Low, Medium, High (setting "leds", 2 by default).
#include "fig_os.h"
#include "fig_hw.h"
#include "fig_app_icon.h"
#include "board.h"
#include "settings.h"
#include "face.h"
#include "fig_notify.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define N 5
#define PI_F FIG_PI
typedef struct { float r, g, b; } rgbf;

static int count = -1;
static float ledA[N];                             // where each light is: radians clockwise from 12 (fig_leds_angle)
static int8_t gauge[N], nGauge;                   // the gauge's lights, clockwise from its start (gauge_setup)
static float gaugeA0, gaugeSweep;                 // its start and its sweep, clockwise
static int strength = -1;                         // 0 off, 1…3
static float ledT;

// the knob
static float posT = -1, posShown = -1;            // where it is 0…1 (its target, and where it's drawn: it glides)
static float posA;                                 // its presence: 1 while turning, fading out after
static bool posFill;                               // a value (a fill) or a place (a dot)
static float posStep;                              // a turn with no place to show: a dot that steps round
static float bumpA;                                // an end reached: the end light brightens for a moment
static rgbf knobC = { 1, 1, 1 };
// a control on the ring (fig__leds_ring: posT == -3): its head at an angle (a point, or an arc `ringH` either side) and
// a sweep behind it from ringFrom over ringLen, at the angles the control draws them, in its colour
// (in PSRAM, made at the first: statics are internal RAM)
typedef struct { float head, h, level, from, len; } ring_t;
static ring_t *ring;
static bool tintSet; static rgbf tintC;           // fig__leds_tint: this turn's colour (the launcher's app in focus)

// app layer: its values (fig_leds_set), or its picture in physical light (fig_leds_begin, _point, _arc)
static const fig_app_t *appOwner;
static rgbf appC[N]; static bool appOn;
static rgbf appLight[N]; static bool appShapes;

// a lamp (fig_leds_lamp): under everything, also with the screen off
static rgbf lampC; static float lampLevel; static int lampFx; static const fig_app_t *lampApp;

// flashes and alert
static rgbf flashC; static float flashT = -1, flashLen;
static const fig_app_t *alertApp; static rgbf alertC; static float alertT = -1, alertUntil;
static bool alertSticky;

// ambient
static bool lockedNow;
static int notesAtLock = -1;
static rgbf noteC;

static void add(rgbf *o, rgbf c, float a);
static rgbf from_hex(uint32_t c) { return (rgbf){ ((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f }; }

/// An app's colour for the lights: its seed, pushed to full saturation and value (an LED's dim colours read as white).
static rgbf app_colour_rgb(uint32_t seed)
{
    rgbf c = from_hex(seed & 0xFFFFFF);
    float mx = fmaxf(c.r, fmaxf(c.g, c.b)), mn = fminf(c.r, fminf(c.g, c.b));
    if (mx < 0.01f) return (rgbf){ 1, 1, 1 };
    // more saturated: the distance from the grey stretched, then the brightest channel to 1
    float k = mx - mn > 0.05f ? 1.6f : 1;
    c.r = mn + (c.r - mn) * k; c.g = mn + (c.g - mn) * k; c.b = mn + (c.b - mn) * k;
    c.r -= mn * 0.6f; c.g -= mn * 0.6f; c.b -= mn * 0.6f;
    mx = fmaxf(c.r, fmaxf(c.g, c.b));
    if (mx <= 0) return (rgbf){ 1, 1, 1 };
    c.r = fmaxf(0, c.r / mx); c.g = fmaxf(0, c.g / mx); c.b = fmaxf(0, c.b / mx);
    return c;
}
/// How colourful c is (chroma, 0…1).
static float chroma(uint32_t c)
{
    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    return (mx - mn) / 255.0f;
}

/// The colour an icon reads as: of its colours, the one that covers most of it, weighted by how colourful it is (a
/// white disc with a blue glyph reads blue; Timer's blue disc reads blue though its seed is yellow). 0: none found.
static uint32_t icon_colour(const fig_app_icon_t *ic)
{
    if (!ic) return 0;
    uint32_t best = 0; float bestW = 0;
    if (ic->nc && ic->pal && ic->npal) {                   // the colour form: count each palette entry in its smallest size
        const fig_icon_image_t *im = &ic->img[ic->nc - 1];
        uint16_t cnt[256];                                 // (on the stack: statics are internal RAM)
        memset(cnt, 0, sizeof cnt);
        int px = im->m.w * im->m.h, d = im->d;
        if (im->m.px) for (int i = 0; i < px; i++) cnt[im->m.px[i]]++;
        cnt[0] += (uint16_t)(d * d * 0.785f - px > 0 ? d * d * 0.785f - px : 0);   // the disc round the art
        for (int i = 0; i < ic->npal && i < 256; i++) {
            float w = cnt[i] * chroma(ic->pal[i]) * chroma(ic->pal[i]);
            if (w > bestW) { bestW = w; best = ic->pal[i]; }
        }
    } else if (ic->nm) {                                   // the flat form: the disc, the glyph, the accent
        const uint32_t c[3] = { ic->disc, ic->glyph, ic->accent };
        const float area[3] = { 1, 0.4f, 0.15f };
        for (int i = 0; i < 3; i++) { float w = area[i] * chroma(c[i]) * chroma(c[i]); if (w > bestW) { bestW = w; best = c[i]; } }
    }
    return bestW > 0.002f ? best : 0;
}

static rgbf app_colour(const fig_app_t *app)
{
    if (!app) return (rgbf){ 1, 0.92f, 0.82f };        // the system's screens: a warm white, not a hue of their own
    // (worked out once an app; the table in PSRAM: statics are internal RAM)
    static struct { const fig_app_t *app; uint32_t col; } *seen; static int nSeen;
    if (!seen) seen = heap_caps_calloc(16, sizeof *seen, MALLOC_CAP_SPIRAM);
    for (int i = 0; seen && i < nSeen; i++) if (seen[i].app == app) return seen[i].col ? app_colour_rgb(seen[i].col) : app_colour_rgb(app->seed_now ? app->seed_now() : app->seed);
    uint32_t c = icon_colour(app->icon_image);
    if (seen && nSeen < 16) { seen[nSeen].app = app; seen[nSeen].col = c; nSeen++; }
    return app_colour_rgb(c ? c : app->seed_now ? app->seed_now() : app->seed);
}
/// The colour of what an app is (its icon's), for the launcher's app in focus.
uint32_t fig__leds_app_rgb(const fig_app_t *app)
{
    rgbf c = app_colour(app);
    return (uint32_t)(c.r * 255) << 16 | (uint32_t)(c.g * 255) << 8 | (uint32_t)(c.b * 255);
}

/// Light i's place, measured on the board (fig_leds_angle).
static float angle_of(int i)
{
    // light 0 at 108° (about 4 o'clock), then 72° anticlockwise each: 36°, 324°, 252°, 180° (light 4 at 6 o'clock).
    // Measured with a test app's mark round the rim (LED Test, since removed): a mark at light 2's assumed place lit
    // light 5, at 4's lit 2 (seen on the board)
    float a = (108 - 72 * i) * PI_F / 180;
    return a < 0 ? a + 2 * PI_F : a;
}

/// The gauge round the ring (a list's place, a value, a timer's progress): clockwise from the first light at or past
/// 7 o'clock to the last at or before 5 o'clock, so the gap is at the bottom as on a dial, each end is one light alone,
/// and the two ends never share a light. On the CrowPanel: light 3 (8 o'clock) round the top to light 0 (4 o'clock),
/// 216°; light 4, at 6 o'clock, is the gap.
static void gauge_setup(void)
{
    nGauge = 0;
    float u[N];                                            // each light clockwise from 6 o'clock, 0…2π
    for (int i = 0; i < count; i++) { u[i] = fmodf(ledA[i] - PI_F + 4 * PI_F, 2 * PI_F); }
    for (int i = 0; i < count; i++) if (count < 3 || (u[i] >= PI_F / 6 - 0.01f && u[i] <= 2 * PI_F - PI_F / 6 + 0.01f)) gauge[nGauge++] = i;
    for (int a = 1; a < nGauge; a++)                       // in order, clockwise
        for (int b = a; b > 0 && u[gauge[b]] < u[gauge[b - 1]]; b--) { int8_t t = gauge[b]; gauge[b] = gauge[b - 1]; gauge[b - 1] = t; }
    if (!nGauge) return;
    gaugeA0 = ledA[gauge[0]];
    gaugeSweep = u[gauge[nGauge - 1]] - u[gauge[0]];
}

static void load(void)
{
    if (count < 0) {
        count = board_led_count();
        if (count > N) count = N;
        for (int i = 0; i < count; i++) ledA[i] = angle_of(i);
        gauge_setup();
    }
    if (strength < 0) {
        char v[4] = "";
        strength = settings_get("leds", v, sizeof v) ? atoi(v) : 2;
        if (strength < 0 || strength > 3) strength = 2;
    }
}

int fig_leds_count(void) { load(); return count; }
int fig__leds_strength(void) { load(); return strength; }
void fig__leds_strength_set(int s)
{
    char v[4];
    strength = s < 0 ? 0 : s > 3 ? 3 : s;
    snprintf(v, sizeof v, "%d", strength);
    settings_set("leds", v);
}

float fig_leds_angle(int i)
{
    load();
    return i < 0 || i >= count ? -1 : ledA[i];
}

// ----- light round the ring, in physical light (design/os/leds.md) -----
//
// The OS sends v^2.2: light given off goes as v^2.2, not v. Shapes are added here as light (w, 0…1 per light) and
// encoded once (w^(1/2.2)) when sent, so two lights sharing a point give off what one would, and the point's middle
// (the lights' centroid) moves evenly with its angle.

/// The share of a point of light at angle a that light i gives, in physical light: 1 on its place, falling evenly to 0
/// one light's spacing away, so two neighbours always add up to 1.
static float ring_point(int i, float a)
{
    float d = fabsf(remainderf(a - ledA[i], 2 * PI_F)) * count / (2 * PI_F);
    return d < 1 ? 1 - d : 0;
}

/// An arc from a − h to a + h: the point's share averaged along it (7 places, more for an arc wider than ~1.5 lights'
/// spacing, so it stays smooth); the same light in all as a point.
static float ring_arc(int i, float a, float h)
{
    if (h <= 0) return ring_point(i, a);
    int m = (int)ceilf(h / (2 * PI_F / count / 4));
    if (m < 3) m = 3;
    float w = 0;
    for (int k = -m; k <= m; k++) w += ring_point(i, a + h * k / m);
    return w / (2 * m + 1);
}

/// Physical light back to the value the OS sends (it raises to 2.2).
static float enc(float w) { return w <= 0 ? 0 : powf(w > 1 ? 1 : w, 1 / 2.2f); }

void fig_leds_begin(const fig_app_t *app)
{
    load();
    appOwner = app; appOn = true; appShapes = true;
    memset(appLight, 0, sizeof appLight);
}

static void shape(const fig_app_t *app, float a, float h, uint32_t rgb, float level)
{
    load();
    if (!count || !app) return;
    if (appOwner != app || !appOn || !appShapes) fig_leds_begin(app);   // (no begin yet: one now)
    if (!(level > 0)) return;
    if (level > 1) level = 1;
    rgbf c = from_hex(rgb);
    float l = powf(level, 2.2f), r = powf(c.r, 2.2f) * l, g = powf(c.g, 2.2f) * l, b = powf(c.b, 2.2f) * l;
    for (int i = 0; i < count; i++) {
        float w = ring_arc(i, a, h);
        appLight[i].r += r * w; appLight[i].g += g * w; appLight[i].b += b * w;
    }
}
void fig_leds_point(const fig_app_t *app, float angle, uint32_t rgb, float level) { shape(app, angle, 0, rgb, level); }
void fig_leds_arc(const fig_app_t *app, float angle, float half_width, uint32_t rgb, float level)
{
    float h = half_width < 0 ? -half_width : half_width;
    shape(app, angle, h > PI_F ? PI_F : h, rgb, level);    // (past half a turn the arc is the whole ring)
}

float fig_leds_glide(float shown, float target, float dt)
{
    return shown + remainderf(target - shown, 2 * PI_F) * (1 - expf(-(dt > 0 ? dt : 0) * 14));
}

/// The app's picture as it will be sent before the ceiling (3 × count values, 0…1, perceptual); the count. For the
/// host's test of the composition (sys_test.c).
int fig__leds_picture(float *rgb)
{
    load();
    for (int i = 0; i < count; i++) {
        rgbf c = appShapes ? (rgbf){ enc(appLight[i].r), enc(appLight[i].g), enc(appLight[i].b) } : appC[i];
        rgb[3 * i] = c.r; rgb[3 * i + 1] = c.g; rgb[3 * i + 2] = c.b;
    }
    return count;
}

void fig_leds_set(const fig_app_t *app, const uint32_t *rgb, int n)
{
    if (!rgb) { if (appOwner == app) { appOn = false; appShapes = false; appOwner = NULL; } return; }
    appOwner = app; appOn = true; appShapes = false;
    for (int i = 0; i < N; i++) appC[i] = i < n ? from_hex(rgb[i]) : (rgbf){ 0, 0, 0 };
}

void fig_leds_fill(const fig_app_t *app, uint32_t rgb, float level)
{
    uint32_t c[N];
    rgbf f = from_hex(rgb);
    level = level < 0 ? 0 : level > 1 ? 1 : level;
    for (int i = 0; i < N; i++) c[i] = (uint32_t)(f.r * level * 255) << 16 | (uint32_t)(f.g * level * 255) << 8 | (uint32_t)(f.b * level * 255);
    fig_leds_set(app, c, N);
}

void fig_leds_lamp(const fig_app_t *app, uint32_t rgb, float level, fig_leds_effect_t fx)
{
    if (level <= 0) { if (!lampApp || lampApp == app) { lampLevel = 0; lampApp = NULL; } return; }
    lampApp = app; lampC = from_hex(rgb); lampLevel = level > 1 ? 1 : level; lampFx = fx;
}

/// HSV (h 0…1) to colour, for the rainbow.
static rgbf hsv(float h, float sat, float v)
{
    h = h - floorf(h);
    float i = floorf(h * 6), f = h * 6 - i, p = v * (1 - sat), q = v * (1 - f * sat), t = v * (1 - (1 - f) * sat);
    switch ((int)i % 6) {
    case 0: return (rgbf){ v, t, p }; case 1: return (rgbf){ q, v, p }; case 2: return (rgbf){ p, v, t };
    case 3: return (rgbf){ p, q, v }; case 4: return (rgbf){ t, p, v }; default: return (rgbf){ v, p, q };
    }
}

/// The lamp's five colours now.
static void lamp_draw(rgbf *o)
{
    for (int i = 0; i < N; i++) {
        rgbf c = lampC;
        float k = lampLevel;
        switch (lampFx) {
        case FIG_LEDS_BREATHE: k *= 0.25f + 0.75f * (0.5f - 0.5f * cosf(ledT * 2 * 3.14159f / 4.5f)); break;
        case FIG_LEDS_CANDLE: {                                // a flicker: three slow waves and a quick one, per light
            float n = 0.55f * sinf(ledT * 2.1f + i * 1.7f) + 0.3f * sinf(ledT * 5.3f + i * 2.9f) + 0.15f * sinf(ledT * 13.7f + i);
            k *= 0.72f + 0.28f * n;
            c.g *= 0.9f + 0.1f * n;
            break;
        }
        case FIG_LEDS_RAINBOW: c = hsv(ledT * 0.08f + i / (float)N, 1, 1); break;
        case FIG_LEDS_COMET: {
            float p = fmodf(ledT * 2.2f, (float)N), d = fabsf(i - p); if (d > N / 2.0f) d = N - d;
            k *= 0.12f + 0.88f * fmaxf(0, 1 - d / 1.6f);
            break;
        }
        default: break;
        }
        add(&o[i], c, k);
    }
}

void fig_leds_alert(const fig_app_t *app, uint32_t rgb)
{
    alertApp = app; alertC = rgb ? from_hex(rgb) : app_colour(app);
    if (alertT < 0) alertT = 0;
    alertSticky = true;
}
void fig_leds_alert_end(const fig_app_t *app) { if (!app || app == alertApp) { alertT = -1; alertSticky = false; } }

static void flash(rgbf c, float len) { flashC = c; flashT = 0; flashLen = len; }
void fig_leds_flash(const fig_app_t *app, uint32_t rgb) { flash(rgb ? from_hex(rgb) : app_colour(app), 0.6f); }

/// A notification arrived (notify.c).
void fig__leds_notify(const fig_app_t *app)
{
    noteC = app_colour(app);
    if (!lockedNow) flash(noteC, 0.9f);              // with the screen off: the still light at 6 o'clock instead
}

/// A sound was asked for (audio.c): an alarm's ring is the lights' too, for 1.6 s from each ring (the apps ring again
/// until the user acts, so it keeps pulsing as long as they do).
void fig__leds_sfx(int kind)
{
    if (kind != FIG_SFX_ALARM) return;
    const fig_app_t *fg = fig_app_foreground();
    if (!alertSticky) alertC = app_colour(fg);
    if (alertT < 0) alertT = 0;
    alertUntil = ledT + 1.6f;
}

/// This turn's colour, from the screen that took it (the launcher: the app in focus; quick settings: white).
void fig__leds_tint(uint32_t rgb) { tintSet = true; tintC = app_colour_rgb(rgb); }

/// The knob turned (rotary.c): `level` where it is now 0…1 (< 0: unknown), `value` a value it sets (a fill) rather
/// than a place (a dot), `used` false at an end.
void fig__leds_knob(int d, float level, bool value, bool used)
{
    load();
    if (!count) return;
    const fig_screen_t *top = fig_nav_top();
    knobC = tintSet ? tintC : app_colour(top ? top->app : NULL);
    tintSet = false;
    posA = 1;
    if (!used) { bumpA = 1; if (posT < 0) { posT = posShown = d > 0 ? 1 : 0; posFill = false; } return; }
    if (level >= 0) {
        if (posT < 0 || posShown < 0 || posFill != value) posShown = level;
        posT = level; posFill = value;
    } else {                                           // no place to show: a dot stepping along the row, round
        if (posT != -2) posShown = posStep;
        posStep += d > 0 ? 1 : -1;
        posFill = false;
        posT = -2;
    }
}

/// A control on the ring shows itself where it is drawn (rotary.c, fig__ring_lit): `head` the angle of its dot or its
/// fill's end (radians clockwise from 12, as fig_leds_angle), `half` an arc either side of it (0: a point), `level` its
/// brightness 0…1; `len` > 0 a sweep lit behind it from `from` (the fill of a dial, a gauge's value) at a lower level.
void fig__leds_ring(float head, float half, float level, float from, float len, uint32_t rgb)
{
    load();
    if (!count) return;
    if (!ring && !(ring = heap_caps_calloc(1, sizeof *ring, MALLOC_CAP_SPIRAM))) return;
    knobC = from_hex(rgb);
    tintSet = false;
    posA = 1; posT = -3; posFill = false; bumpA = 0;
    *ring = (ring_t){ head, half, level < 0 ? 0 : level > 1 ? 1 : level, from, len };
}

/// The share of light i in a sweep from `from` clockwise over `len`, in physical light: the point's share summed along
/// it (a light inside the sweep 1, one at its edge in part), so a sweep that grows lights the next light evenly.
static float ring_sweep(int i, float from, float len)
{
    if (len <= 0) return 0;
    int m = (int)ceilf(len / (2 * PI_F / count / 8));
    float w = 0, da = len / m;
    for (int k = 0; k < m; k++) w += ring_point(i, from + (k + 0.5f) * da);
    w *= da * count / (2 * PI_F);
    return w > 1 ? 1 : w;
}

/// Any press or touch ends an alert (the user is there).
void fig__leds_input(void) { if (alertT >= 0) { alertT = -1; alertSticky = false; } }

void fig__leds_lock(bool locked)
{
    lockedNow = locked;
    notesAtLock = locked ? fig_notes_count() : -1;
}

/// Something on the lights moves: the frame loop runs (also with the screen off) this often.
bool fig__leds_busy(void)
{
    load();
    if (!count) return false;
    if (lampLevel > 0 && lampFx != FIG_LEDS_STEADY) return true;     // (a lamp is the user's light: whatever the strength)
    if (!strength) return false;
    if (alertT >= 0 || flashT >= 0) return true;
    return lockedNow && notesAtLock >= 0 && fig_notes_count() > notesAtLock;
}

static void add(rgbf *o, rgbf c, float a)
{
    if (a <= 0) return;
    o->r = o->r * (1 - a) + c.r * a; o->g = o->g * (1 - a) + c.g * a; o->b = o->b * (1 - a) + c.b * a;
}

/// Each frame (os.c): advance and send.
void fig__leds_step(float dt)
{
    load();
    if (!count) return;
    ledT += dt;
    rgbf o[N];
    memset(o, 0, sizeof o);
    rgbf lamp[N];                                          // a lamp: its own layer, its own ceiling (it's the user's light,
    memset(lamp, 0, sizeof lamp);                          //  whatever the OS's lights' strength)
    if (lampLevel > 0) lamp_draw(lamp);
    if (strength) {
        // ambient: with the screen off
        if (lockedNow) {
            if (notesAtLock >= 0 && fig_notes_count() > notesAtLock)   // one light at 6 o'clock, very dim, still
                for (int i = 0; i < count; i++) add(&o[i], noteC, 0.35f * enc(ring_point(i, PI_F)));
        } else {
            // the app in front's own
            const fig_app_t *fg = fig_app_foreground();
            bool owned = appOn && appOwner && fg == appOwner;
            if (owned) {                                       // an app that sets its lights owns them: nothing of the
                for (int i = 0; i < N; i++) {                  //  OS's under or over them but its flashes and alarms
                    if (!appShapes) { o[i] = appC[i]; continue; }   //  (the knob's dot ran over Orbit's paddle, 2026-11-09)
                    o[i] = (rgbf){ enc(appLight[i].r), enc(appLight[i].g), enc(appLight[i].b) };   // its picture, encoded once
                }
                memset(lamp, 0, sizeof lamp);
                posA = 0; posT = -1; posShown = -1; bumpA = 0;
            }
            // the knob: a light round the ring at its place, or the gauge filled to its value; steady while turning, fading
            // 1.5 s after. A place is a point in physical light (shared between two lights, no dip as it moves); a turn
            // with no place moves it one light round per detent, the way the knob turned (clockwise: clockwise)
            if (posA > 0) {
                float gs = 1 - expf(-dt * 18);
                float k = posA > 0.4f ? 1 : posA / 0.4f;      // (it fades over its last 0.6 s)
                if (posT == -3) {                             // a control on the ring: where it draws itself, no glide
                    for (int i = 0; i < count; i++)           //  (the control's own spring already moves it)
                        add(&o[i], knobC, k * enc(fmaxf(ring->level * ring_arc(i, ring->head, ring->h), 0.3f * ring_sweep(i, ring->from, ring->len))));
                } else if (posT == -2) {                             // stepping round from 6 o'clock: it glides to its step
                    posShown += (posStep - posShown) * gs;
                    float a = PI_F + posShown * 2 * PI_F / count;
                    for (int i = 0; i < count; i++) add(&o[i], knobC, k * 0.6f * enc(ring_point(i, a)));
                } else if (posT >= 0) {
                    posShown += (posT - posShown) * gs;
                    if (posFill) {                            // a value: the whole ring fills clockwise from 6 o'clock, its
                        float len = posShown * 2 * PI_F;      //  end the brightest (a ring, not a row: 2026-11-11)
                        for (int i = 0; i < count; i++)
                            add(&o[i], knobC, k * enc(fmaxf(0.8f * ring_point(i, PI_F + len), 0.3f * ring_sweep(i, PI_F, len))));
                    } else {                                  // a place: a point on the gauge (the first row at its start)
                        float a = gaugeA0 + posShown * gaugeSweep;
                        for (int i = 0; i < count; i++) add(&o[i], knobC, k * 0.6f * enc(ring_point(i, a)));
                    }
                    if (bumpA > 0 && nGauge) add(&o[gauge[posT > 0.5f ? nGauge - 1 : 0]], knobC, bumpA * 0.3f);   // at an end: that light, a moment
                }
                posA -= dt / 1.5f;
                if (posA <= 0) { posT = -1; posShown = -1; }
            }
            if (bumpA > 0) bumpA -= dt / 0.3f;
        }
        // a flash: two pulses (a notification) or one
        if (flashT >= 0) {
            float t = flashT / flashLen, k = sinf(t * 3.14159f);   // one soft pulse
            for (int i = 0; i < N; i++) add(&o[i], flashC, k * 0.5f);
            flashT += dt;
            if (flashT >= flashLen) flashT = -1;
        }
        // an alert: every light, a 1 s pulse, a light running round over it
        if (alertT >= 0) {
            float k = 0.25f + 0.75f * (0.5f - 0.5f * cosf(alertT * 2 * 3.14159f));
            for (int i = 0; i < N; i++) add(&o[i], alertC, k);
            alertT += dt;
            if (!alertSticky && ledT > alertUntil) alertT = -1;
        }
    }
    // to the board: the strength's ceiling times the screen's brightness (the lights are its edge: they dim with it),
    // and a gamma so a fade looks even. With the screen off what shows (an alarm, a glow, a timer) keeps a low level.
    static const float CEIL[4] = { 0, 0.22f, 0.45f, 0.8f };
    extern int fig_brightness(void);
    extern bool fig__screen_dimmed(void);
    float screenK = lockedNow ? 0.35f : (0.2f + 0.8f * (fig_brightness() - 1) / 7.0f) * (fig__screen_dimmed() ? 0.4f : 1);
    const float LAMP_CEIL = 0.85f;
    uint8_t px[3 * N];
    for (int i = 0; i < N; i++) {
        float c[3] = { o[i].r, o[i].g, o[i].b }, l[3] = { lamp[i].r, lamp[i].g, lamp[i].b };
        for (int k = 0; k < 3; k++) {
            float v = c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k], w = l[k] < 0 ? 0 : l[k] > 1 ? 1 : l[k];
            v = fmaxf(powf(v, 2.2f) * CEIL[strength] * screenK, powf(w, 2.2f) * LAMP_CEIL) * 255;   // the brighter of the two
            px[3 * i + k] = (uint8_t)(v + 0.5f);
        }
    }
    board_leds(px, count);
}
