// The system's Settings (the prototype's SCREENS.settings, wifi, volume, brightness, battery, about; sheet 25–30): a
// list of the device's settings, each opening its own screen.
#include "fig_os.h"
#include "fig_hw.h"
#include "board.h"
#include "fig_version.h"
#include "fig_perm_int.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "fig_list.h"
#include "fig_device.h"
#include "fig_home.h"
#include "figos.h"
#include "fig_notify.h"
#include "widgets.h"

#define C 233.0f
#define PI_F FIG_PI
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// ----- the device -----

static int volume = 7, volumeBefore = 7, brightness = 8;
static bool dnd;
// Vibration (Settings › Vibration, a board with a motor): what a notification and an alarm buzz with. Off, Weak (35 %:
// the lightest this ERM still turns), Standard and Strong (the stock's 250/255 for 300 ms and 255/255 for 700 ms)
static const struct { const char *name; float k; int ms; } VIB[] = { { "Off", 0, 0 }, { "Weak", 0.35f, 300 },
                                                                      { "Standard", 0.98f, 300 }, { "Strong", 1, 700 } };
#define NVIB (int)(sizeof VIB / sizeof VIB[0])
static int vib = 2;

void fig_device_apply(void)
{
    char b[8];
    if (settings_get("vol", b, sizeof b)) volume = atoi(b);
    if (settings_get("bright", b, sizeof b)) brightness = atoi(b);
    dnd = settings_get("dnd", b, sizeof b) && b[0] == '1';
    if (settings_get("vib", b, sizeof b) && b[0] >= '0' && b[0] < '0' + NVIB) vib = b[0] - '0';
    if (volume < 0 || volume > 10) volume = 7;
    if (brightness < 1 || brightness > 8) brightness = 8;
    audio_volume(volume * 10);
    board_brightness(brightness * 100 / 8);
}
int fig_volume(void) { return volume; }
void fig_volume_set(int v)
{
    char b[8];
    volume = v < 0 ? 0 : v > 10 ? 10 : v;
    audio_volume(volume * 10);
    snprintf(b, sizeof b, "%d", volume);
    settings_set("vol", b);
}
// the board's own do-not-disturb when it has one (the watch's: the phone sets it too), else figOS's
extern int board_dnd(int set);
bool fig_dnd(void) { int b = board_dnd(-1); return b >= 0 ? b : dnd; }
bool fig__dnd_now(void) { int b = board_dnd(-2); return b >= 0 ? b : dnd; }
void fig_dnd_set(bool on) { if (board_dnd(on) < 0) { dnd = on; settings_set("dnd", on ? "1" : "0"); } }
int fig__vib(void) { return vib; }
void fig__vib_set(int v) { char b[2] = { (char)('0' + v), 0 }; vib = v; settings_set("vib", b); }
void fig__vib_buzz(int times) { fig__vibrate(VIB[vib].ms * times, VIB[vib].k); }
void fig_mute_toggle(void)
{
    if (volume) { volumeBefore = volume; fig_volume_set(0); }
    else fig_volume_set(volumeBefore ? volumeBefore : 7);
}
void fig_volume_preview(int v) { volume = v < 0 ? 0 : v > 10 ? 10 : v; audio_volume(volume * 10); }
int fig_brightness(void) { return brightness; }
void fig_brightness_preview(int v) { brightness = v < 1 ? 1 : v > 8 ? 8 : v; board_brightness(brightness * 100 / 8); }
void fig_brightness_set(int v)
{
    char b[8];
    brightness = v < 1 ? 1 : v > 8 ? 8 : v;
    board_brightness(brightness * 100 / 8);
    snprintf(b, sizeof b, "%d", brightness);
    settings_set("bright", b);
}

// ----- the sliders (ui/pill.c): each page's pill and the row's, in PSRAM; the values are the device's, in stops -----

#define BRIGHT_STOPS 8
#define VOL_STOPS 11
static const float VOL_AT[VOL_STOPS] = { 0, 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1 };
static const float BRIGHT_AT[BRIGHT_STOPS] = { 0.125f, 0.25f, 0.375f, 0.5f, 0.625f, 0.75f, 0.875f, 1 };
static struct { fig_pill_t vol, bright, row; float volV, brightV, rowV; fig_xf_t rowF; float rowA; bool rowShown; } *Pl;

static void pills_alloc(void) { if (!Pl) Pl = heap_caps_calloc(1, sizeof *Pl, MALLOC_CAP_SPIRAM); }
/// Where the row draws: through its item's transform, shrunk about its middle so its ends stay inside the glass as it
/// scrolls toward the edge (a list re-outlines its buttons' corners; a capsule keeps its shape).
static void pill_row_at(const fig_xf_t *f, float a)
{
    if (!Pl) return;
    const float R = 227, hw = 207, hh = 52;
    float cy = FIG_Y(f, hh), dy = fabsf(cy - C), cr = hh * f->k, q = (R - cr) * (R - cr) - dy * dy;
    float half = q > 0 ? sqrtf(q) + cr : cr, m = half / (hw * f->k);
    if (m > 1) m = 1;
    Pl->rowF = (fig_xf_t){ f->k * m, f->tx + (hw - C) * f->k * (1 - m), f->ty + (hh - C) * f->k * (1 - m) };
    Pl->rowA = a; Pl->rowShown = true;
}

// ----- a list of buttons (Settings) -----

#define MAXROWS 50                       // (Settings › Apps: its header and every app, 48 built-in and installed)
typedef struct { fig_list_t L; fig_button_t b[MAXROWS]; char sub[MAXROWS][48]; const char *head; int kind[MAXROWS]; } rows_t;

static void rows_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    rows_t *R = L->ctx;
    if (i == 0) { fig_list_header(f, a, R->head, w / 2, 32); return; }
    if (R->kind[i] == 1) { fig_list_subheader(f, a, R->b[i].label, 28, 32); return; }
    if (R->kind[i] == 3) { pill_row_at(f, a); return; }      // the slider's own row (draw_moving draws it)
    if (R->kind[i] == 2) {          // a note
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->b[i].label, w - 48, 4, FIG_TEXT_CENTER), f, 24, 10, fig_theme()->onSurfaceVariant, a);
        return;
    }
    fig_button_draw(f, a, &R->b[i], 0, 0, w, h, r, 1, pressed);
}

static void rows_layout(rows_t *R, int n)
{
    R->L.n = n; R->L.draw = rows_item; R->L.ctx = R;
    R->L.h[0] = FIG_LIST_HEADER_H; R->L.w[0] = FIG_LIST_HEADER_W; R->L.r0[0] = 0;
    for (int i = 1; i < n; i++) {
        R->L.w[i] = R->kind[i] == 2 ? 340 : FIG_ROW_W;
        R->L.r0[i] = R->kind[i] ? 0 : FIG_RADIUS_L;
        R->L.h[i] = R->kind[i] == 1 ? 80 : R->kind[i] == 2 ? 140 : R->kind[i] == 3 ? 104 : (int16_t)fig_button_height(&R->b[i], FIG_ROW_W);
    }
    fig_list_reset(&R->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

// ----- Settings -----

static rows_t *Sp;                        // PSRAM
#define S (*Sp)
extern const fig_screen_t FIG_SCREEN_VOLUME, FIG_SCREEN_BRIGHTNESS, FIG_SCREEN_BATTERY, FIG_SCREEN_ABOUT, FIG_SCREEN_APPS,
                          FIG_SCREEN_LINK, FIG_SCREEN_DISPLAY;
static void off_after_name(char *out, size_t n, int sec) { if (sec >= 60) snprintf(out, n, "%d min", (sec / 60) % 100); else snprintf(out, n, "%d s", sec % 100); }
extern bool board_phone_link(void);                     // (qs.c)

// The rows this board shows (fig_hw.h): Volume is Lights on a board with LEDs and no speaker; Battery only with one.
// sRow[k] is the row shown k-th (1…), sN how many with the header.
static int sRow[13], sN;
static bool lightsRow(void) { return !fig_has(FIG_HW_SPEAKER) && fig_has(FIG_HW_LEDS); }
static void settings_rows(void)
{
    sN = 1;
    for (int i = 1; i < 11; i++) {
        if (i == 2) continue;                            // Connected devices: figOS Link, over Wi-Fi, which the watch lacks
        if (i == 3 && !fig_has(FIG_HW_SPEAKER) && !fig_has(FIG_HW_LEDS)) continue;
        if (i == 5 && !fig_has(FIG_HW_BATTERY)) continue;
        sRow[sN++] = i;
        if (i == 3 && fig_has(FIG_HW_VIBRATE)) sRow[sN++] = 12;   // Vibration, beside the sound
    }
    sRow[sN++] = 11;                                     // Date & time, last (sys/datetime_ui.c)
}
static const char *const LIGHTS_NAME[4] = { "Off", "Low", "Medium", "High" };
extern int fig__leds_strength(void);
extern void fig__leds_strength_set(int s);

static void settings_fill(void)
{
    int bat = board_battery(NULL, NULL);
    memset(S.kind, 0, sizeof S.kind);
    S.head = "Settings";
    snprintf(S.sub[1], sizeof S.sub[1], "%s", board_phone_link() ? "Phone connected" : "Not connected");
    snprintf(S.sub[3], sizeof S.sub[3], volume ? "%d of 10" : "Muted", volume);
    char off[12];
    off_after_name(off, sizeof off, fig_screen_off_after());
    if (fig_screen_off_after() > 0) snprintf(S.sub[4], sizeof S.sub[4], "%d of 8 · off after %s", brightness, off);
    else snprintf(S.sub[4], sizeof S.sub[4], "%d of 8", brightness);
    snprintf(S.sub[5], sizeof S.sub[5], "%d%%", bat < 0 ? 0 : bat);
    const struct { int icon; const char *label; } rows[] = { { 0 }, { FIG_ICON_BLUETOOTH, "Bluetooth" }, { FIG_ICON_DEVICES, "Connected devices" },
        { FIG_ICON_VOLUME, "Volume" }, { FIG_ICON_LIGHT_MODE, "Display" }, { FIG_ICON_BATTERY, "Battery" }, { FIG_ICON_PLAY, "Gestures" },
        { FIG_ICON_INFO, "About" }, { FIG_ICON_WATCH, "Face" }, { FIG_ICON_APPS, "Apps" }, { FIG_ICON_SETTINGS, "System" },
        { FIG_ICON_SCHEDULE, "Date & time" }, { FIG_ICON_NOTIFICATIONS, "Vibration" } };
    snprintf(S.sub[12], sizeof S.sub[12], "%s", VIB[vib].name);
    { extern void fig__datetime_row_line(char *out, size_t n); fig__datetime_row_line(S.sub[11], sizeof S.sub[11]); }
    snprintf(S.sub[6], sizeof S.sub[6], "Take the tour");
    snprintf(S.sub[8], sizeof S.sub[8], "%s", fig__face_name());            // Face: the current one (an app's name too)
    const fig_app_t *fa = fig_face_app();
    if (fa) snprintf(S.sub[9], sizeof S.sub[9], "%s is the face", fa->name);
    snprintf(S.sub[10], sizeof S.sub[10], "Safe mode, reset");
    if (lightsRow()) snprintf(S.sub[3], sizeof S.sub[3], "%s", LIGHTS_NAME[fig__leds_strength()]);
    settings_rows();
    for (int k = 1; k < sN; k++) {
        int i = sRow[k];
        bool lights = i == 3 && lightsRow();
        S.b[k] = (fig_button_t){ .icon = lights ? FIG_ICON_LIGHTBULB : rows[i].icon, .label = lights ? "Lights" : rows[i].label,
                                 .sub = i < 7 || i == 8 || (i == 9 && fa) || i >= 10 ? S.sub[i] : NULL, .trailing = FIG_TRAIL_NONE };
    }
}
static void settings_enter(void)
{
    if (!Sp) Sp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Sp) return;
    settings_fill(); rows_layout(&S, sN);
}
static void settings_step(float dt) { if (!Sp) return; settings_fill(); fig_list_step(&S.L, dt); }
static void settings_draw(const fig_xf_t *f, float a) { fig_list_draw(&S.L, f, a); }
static void settings_press(float x, float y, bool d) { fig_list_press(&S.L, x, y, d); }
static void settings_tap(float x, float y)
{
    extern const fig_screen_t FIG_SCREEN_SYSTEM;
    extern const fig_screen_t FIG_SCREEN_LIGHTS;
    extern const fig_screen_t FIG_SCREEN_DATETIME;
    extern const fig_screen_t FIG_SCREEN_VIBRATION;
    static const fig_screen_t *to[] = { NULL, NULL, &FIG_SCREEN_LINK, &FIG_SCREEN_VOLUME, &FIG_SCREEN_DISPLAY, &FIG_SCREEN_BATTERY, NULL, &FIG_SCREEN_ABOUT, NULL, &FIG_SCREEN_APPS, &FIG_SCREEN_SYSTEM, &FIG_SCREEN_DATETIME, &FIG_SCREEN_VIBRATION };
    int k = fig_list_hit(&S.L, x, y);
    if (k < 1 || k >= sN) return;
    int i = sRow[k];
    if (i == 1) return;                                  // Bluetooth: its line is all there is (the phone pairs it)
    if (i == 3 && lightsRow()) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&FIG_SCREEN_LIGHTS, FIG_ENTER_PUSH); return; }
    fig_sfx(FIG_SFX_CLICK);
    if (i == 6) { fig_tour_start(); return; }            // Gestures: the tour, from the face
    if (i == 8) { fig__face_change(); return; }          // Face: home and the picker (also when an app is the face)
    fig_nav_push(to[i], FIG_ENTER_PUSH);
}
static bool settings_drag(int p, int axis, float dx, float dy, float v) { return fig_list_drag(&S.L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_SETTINGS = { .name = "settings", .time = true, .enter = settings_enter, .step = settings_step,
                                         .draw = settings_draw, .press = settings_press, .tap = settings_tap, .drag = settings_drag };

// ----- Vibration: one radio row a level; a pick buzzes once at it -----

static rows_t *Vp;
static void vib_fill(void)
{
    memset(Vp->kind, 0, sizeof Vp->kind);
    Vp->head = "Vibration";
    for (int k = 0; k < NVIB; k++)
        Vp->b[1 + k] = (fig_button_t){ .icon = -1, .label = VIB[k].name, .kind = vib == k ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
                                       .trailing = vib == k ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF };
}
static void vib_enter(void)
{
    if (!Vp) Vp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Vp) return;
    vib_fill(); rows_layout(Vp, 1 + NVIB);
}
static void vib_step(float dt) { if (Vp) { vib_fill(); fig_list_step(&Vp->L, dt); } }
static void vib_draw(const fig_xf_t *f, float a) { if (Vp) fig_list_draw(&Vp->L, f, a); }
static void vib_press(float x, float y, bool d) { if (Vp) fig_list_press(&Vp->L, x, y, d); }
static void vib_tap(float x, float y)
{
    int i = Vp ? fig_list_hit(&Vp->L, x, y) : -1;
    if (i < 1 || i > NVIB) return;
    fig_sfx(FIG_SFX_CLICK);
    fig__vib_set(i - 1);
    fig__vib_buzz(1);
}
static bool vib_drag(int p, int axis, float dx, float dy, float v) { return Vp && fig_list_drag(&Vp->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_VIBRATION = { .name = "vibration", .time = true, .enter = vib_enter, .step = vib_step,
                                            .draw = vib_draw, .press = vib_press, .tap = vib_tap, .drag = vib_drag };

// ----- Display: Brightness (the M pill as a row: it drags in place) and Screen off after (radio rows) -----

static const int OFF_AFTER[] = { 10, 15, 30, 60, 300 };
#define NOFF (int)(sizeof OFF_AFTER / sizeof OFF_AFTER[0])
#define ROW_PILL 2                    // the pill's row
#define ROW_OFF 4                     // the first radio
#define ROW_RAISE (ROW_OFF + NOFF)    // Raise to wake, on a board that has it (board_raise_wake)
extern int board_raise_wake(int set);
static int8_t raiseOn = -1;           // its state, read on enter (a ux2sys read per frame isn't free)
static rows_t *Dp;
#define Dsp (*Dp)
static void bright_format(float v, char *out, int n) { snprintf(out, n, "%d", (int)roundf(v * BRIGHT_STOPS)); }
static void bright_changed(float v, bool done, void *ctx)
{
    int b = (int)roundf(v * BRIGHT_STOPS);
    if (done) fig_brightness_set(b); else fig_brightness_preview(b);
}
static void display_fill(void)
{
    memset(Dsp.kind, 0, sizeof Dsp.kind);
    Dsp.head = "Display";
    Dsp.kind[1] = 1; Dsp.b[1].label = "Brightness";
    Dsp.kind[ROW_PILL] = 3;
    Dsp.kind[3] = 1; Dsp.b[3].label = "Screen off after";
    for (int k = 0; k < NOFF; k++) {
        bool on = fig_screen_off_after() == OFF_AFTER[k];
        off_after_name(Dsp.sub[ROW_OFF + k], sizeof Dsp.sub[ROW_OFF + k], OFF_AFTER[k]);
        Dsp.b[ROW_OFF + k] = (fig_button_t){ .icon = -1, .label = Dsp.sub[ROW_OFF + k], .kind = on ? FIG_BTN_TONAL : FIG_BTN_CONTAINER,
                                     .trailing = on ? FIG_TRAIL_RADIO_ON : FIG_TRAIL_RADIO_OFF };
    }
    if (raiseOn >= 0)
        Dsp.b[ROW_RAISE] = (fig_button_t){ .icon = -1, .label = "Raise to wake",
                                           .sub = fig_dnd() ? "Off while Do not disturb is on" : "Lift your wrist to turn the screen on",
                                           .trailing = raiseOn ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
}
static void display_enter(void)
{
    if (!Dp) Dp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    pills_alloc();
    if (!Dp || !Pl) return;
    raiseOn = (int8_t)board_raise_wake(-1);
    display_fill(); rows_layout(&Dsp, ROW_RAISE + (raiseOn >= 0));
    Pl->rowV = brightness / (float)BRIGHT_STOPS;
    Pl->row = (fig_pill_t){ .axis = FIG_PILL_H, .size = FIG_PILL_M, .value = &Pl->rowV, .stops = BRIGHT_AT, .n = BRIGHT_STOPS,
                            .icon = FIG_ICON_LIGHT_MODE, .format = bright_format, .changed = bright_changed, .no_fold = true, .nub = 112 };
    fig_pill_init(&Pl->row);
}
static void display_step(float dt)
{
    if (!Dp || !Pl) return;
    display_fill(); fig_list_step(&Dsp.L, dt);
    if (!Pl->row.st.dragging) Pl->rowV = brightness / (float)BRIGHT_STOPS;
    fig_pill_step(&Pl->row, dt);
}
static void display_draw(const fig_xf_t *f, float a) { if (Pl) Pl->rowShown = false; if (Dp) fig_list_draw(&Dsp.L, f, a); }
static void display_moving(const fig_xf_t *f, float a) { if (Pl && Pl->rowShown) fig_pill_draw(&Pl->rowF, Pl->rowA, &Pl->row); }
static bool display_box(int b[4]) { return Pl && Pl->rowShown && fig_pill_moving_box(&Pl->row, b); }
static bool display_claim(float x, float y) { return Pl && Pl->rowShown && fig_pill_swipe_claim(&Pl->row, x, y); }
static void display_press(float x, float y, bool d) { fig_list_press(&Dsp.L, x, y, d); if (Pl) fig_pill_press(&Pl->row, x, y, d && Pl->rowShown); }
static void display_tap(float x, float y)
{
    if (Pl && Pl->rowShown && fig_pill_tap(&Pl->row, x, y)) return;
    int i = fig_list_hit(&Dsp.L, x, y);
    if (i == ROW_RAISE && raiseOn >= 0) { fig_sfx(FIG_SFX_CLICK); raiseOn = (int8_t)board_raise_wake(!raiseOn); return; }
    if (i < ROW_OFF || i >= ROW_OFF + NOFF) return;
    fig_sfx(FIG_SFX_CLICK);
    fig_screen_off_after_set(OFF_AFTER[i - ROW_OFF]);
}
static bool display_drag(int p, int axis, float dx, float dy, float v)
{
    if (Pl && (Pl->row.st.dragging || (p == FIG_DRAG_BEGIN && axis == 0))) return fig_pill_drag(&Pl->row, p, axis, dx, dy, v);
    return fig_list_drag(&Dsp.L, p, axis, dy);
}
const fig_screen_t FIG_SCREEN_DISPLAY = { .name = "display", .time = true, .enter = display_enter, .step = display_step,
                                        .draw = display_draw, .press = display_press, .tap = display_tap, .drag = display_drag,
                                        .draw_moving = display_moving, .moving_box = display_box, .swipe_claim = display_claim };

// ----- Volume and Brightness: the disc pill. The page is the slider; a swipe right is back; mute stays quick settings' tile -----

static void still(const fig_xf_t *f, float a) { (void)f; (void)a; }

static void vol_format(float v, char *out, int n) { int i = (int)roundf(v * 10); if (i) snprintf(out, n, "%d", i); else snprintf(out, n, "Off"); }
static void vol_changed(float v, bool done, void *ctx)
{
    int i = (int)roundf(v * 10);
    if (done) fig_volume_set(i); else fig_volume_preview(i);
}
static void volume_enter(void)
{
    pills_alloc();
    if (!Pl) return;
    Pl->volV = volume / 10.0f;
    Pl->vol = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &Pl->volV, .stops = VOL_AT, .n = VOL_STOPS,
                            .icon = FIG_ICON_VOLUME, .icon_off = FIG_ICON_VOLUME_OFF, .format = vol_format, .changed = vol_changed };
    fig_pill_init(&Pl->vol);
}
static void volume_step(float dt) { if (!Pl) return; if (!Pl->vol.st.dragging) Pl->volV = volume / 10.0f; fig_pill_step(&Pl->vol, dt); }
static void volume_moving(const fig_xf_t *f, float a) { if (Pl) fig_pill_draw(f, a, &Pl->vol); }
static bool volume_box(int b[4]) { return Pl && fig_pill_moving_box(&Pl->vol, b); }
static void volume_press(float x, float y, bool down) { if (Pl) fig_pill_press(&Pl->vol, x, y, down); }
static void volume_tap(float x, float y) { if (Pl) fig_pill_tap(&Pl->vol, x, y); }
static bool volume_drag(int p, int axis, float dx, float dy, float v) { return Pl && fig_pill_drag(&Pl->vol, p, axis, dx, dy, v); }
const fig_screen_t FIG_SCREEN_VOLUME = { .name = "volume", .enter = volume_enter, .step = volume_step, .draw = still, .draw_moving = volume_moving,
                                         .moving_box = volume_box, .press = volume_press, .tap = volume_tap, .drag = volume_drag };

static void bright_enter(void)
{
    pills_alloc();
    if (!Pl) return;
    Pl->brightV = brightness / (float)BRIGHT_STOPS;
    Pl->bright = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &Pl->brightV, .stops = BRIGHT_AT, .n = BRIGHT_STOPS,
                               .icon = FIG_ICON_LIGHT_MODE, .format = bright_format, .changed = bright_changed };
    fig_pill_init(&Pl->bright);
}
static void bright_step(float dt) { if (!Pl) return; if (!Pl->bright.st.dragging) Pl->brightV = brightness / (float)BRIGHT_STOPS; fig_pill_step(&Pl->bright, dt); }
static void bright_moving(const fig_xf_t *f, float a) { if (Pl) fig_pill_draw(f, a, &Pl->bright); }
static bool bright_box(int b[4]) { return Pl && fig_pill_moving_box(&Pl->bright, b); }
static void bright_press(float x, float y, bool down) { if (Pl) fig_pill_press(&Pl->bright, x, y, down); }
static void bright_tap(float x, float y) { if (Pl) fig_pill_tap(&Pl->bright, x, y); }
static bool bright_drag(int p, int axis, float dx, float dy, float v) { return Pl && fig_pill_drag(&Pl->bright, p, axis, dx, dy, v); }
const fig_screen_t FIG_SCREEN_BRIGHTNESS = { .name = "brightness", .enter = bright_enter, .step = bright_step, .draw = still, .draw_moving = bright_moving,
                                             .moving_box = bright_box, .press = bright_press, .tap = bright_tap, .drag = bright_drag };

// ----- Lights (a board with LEDs: leds.c): the disc pill, four stops; the LEDs show each as it's turned to -----

static float lightsV;
static fig_pill_t lightsP;
static void lights_format(float v, char *out, int n) { snprintf(out, n, "%s", LIGHTS_NAME[(int)roundf(v * 3)]); }
static void lights_changed(float v, bool done, void *ctx) { fig__leds_strength_set((int)roundf(v * 3)); }
static const float LIGHTS_AT[4] = { 0, 1 / 3.0f, 2 / 3.0f, 1 };
static void lights_enter(void)
{
    lightsV = fig__leds_strength() / 3.0f;
    lightsP = (fig_pill_t){ .axis = FIG_PILL_V, .size = FIG_PILL_DISC, .value = &lightsV, .stops = LIGHTS_AT, .n = 4,
                            .icon = FIG_ICON_LIGHTBULB, .format = lights_format, .changed = lights_changed };
    fig_pill_init(&lightsP);
}
static void lights_step(float dt) { fig_pill_step(&lightsP, dt); }
static void lights_moving(const fig_xf_t *f, float a) { fig_pill_draw(f, a, &lightsP); }
static bool lights_box(int b[4]) { return fig_pill_moving_box(&lightsP, b); }
static void lights_press(float x, float y, bool down) { fig_pill_press(&lightsP, x, y, down); }
static void lights_tap(float x, float y) { fig_pill_tap(&lightsP, x, y); }
static bool lights_drag(int p, int axis, float dx, float dy, float v) { return fig_pill_drag(&lightsP, p, axis, dx, dy, v); }
const fig_screen_t FIG_SCREEN_LIGHTS = { .name = "lights", .enter = lights_enter, .step = lights_step, .draw = still, .draw_moving = lights_moving,
                                         .moving_box = lights_box, .press = lights_press, .tap = lights_tap, .drag = lights_drag };

// ----- battery -----

static fig_spring_t batP;
static void battery_enter(void)
{
    fig_spring_init(&batP, 0, FIG_SPRING_WEAR_EXPRESSIVE_SLOW_SPATIAL, 0.001f);
    fig_spring_to(&batP, clamp01(board_battery(NULL, NULL) / 100.0f));
}
static void battery_step(float dt) { fig_spring_step(&batP, dt); }
static void battery_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    bool usb = false, charging = false;
    int bat = board_battery(&usb, &charging);
    // the ring: 12 dp, 2 dp from the edge, a 60° gap at the top for TimeText
    const float r = 217 * f->k, a0 = -PI_F / 2 + PI_F / 6, sweep = 2 * PI_F * (1 - 60.0f / 360);
    fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), r, 24 * f->k, a0, a0 + sweep, th->surfaceContainer, a);
    float p = clamp01(batP.value);
    if (p > 0.002f) fig_gfx_arc(FIG_X(f, C), FIG_Y(f, C), r, 24 * f->k, a0, a0 + sweep * p, th->primary, a);
    fig_icon(f, FIG_ICON_BATTERY, C, 162, 48, th->onSurfaceVariant, a);
    char b[16];
    snprintf(b, sizeof b, "%d%%", bat < 0 ? 0 : bat);
    fig_text_c(&FIG_TYPE_NUMERAL_LARGE, b, f, C, 186, th->onSurface, a);
    fig_text_c(&FIG_TYPE_BODY_MEDIUM, usb ? "On USB power" : "On battery", f, C, 282, th->onSurface, a);
    fig_text_c(&FIG_TYPE_BODY_SMALL, charging ? "Charging" : "Not charging", f, C, 318, th->onSurfaceVariant, a);
}
const fig_screen_t FIG_SCREEN_BATTERY = { .name = "battery", .time = true, .enter = battery_enter, .step = battery_step, .draw = battery_draw };

// ----- about: cards of facts -----

static fig_list_t *abp;
#define ab (*abp)
static char nameLine[40], systemLine[48];
static const char *const AB[][2] = {
    { "Name", "" },
    { "Device", "" },
    { "Screen", "" },
    { "System", "" },
    { "Apps", "" },
    { "Diagnostics", "" },
};
static char appsLine[16], screenLine[48], *diagLine;
#define DIAG_MAX 400
__attribute__((weak)) bool board_diag(char *out, int n) { (void)out; (void)n; return false; }
/// Row i's value (the board's own: board.h)
static const char *about_value(int i)
{
    switch (i) {
    case 1: return nameLine;
    case 2: return board_name();
    case 3: return screenLine;
    case 4: return systemLine;
    case 5: return appsLine;
    case 6: return diagLine;
    default: return "";
    }
}
static void about_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    if (i == 0) { fig_list_header(f, a, "About", w / 2, 32); return; }
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    fig_text(&FIG_TYPE_TITLE_MEDIUM, AB[i - 1][0], f, 28, 24, th->onSurface, a);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_LARGE, about_value(i), 358, i == 6 ? 16 : 4, FIG_TEXT_LEFT), f, 28, 24 + 36 + 4, th->onSurfaceVariant, a);
}
static void about_enter(void)
{
    if (!abp) abp = fig_list_alloc();
    if (!abp) return;
    snprintf(systemLine, sizeof systemLine, "figOS " FIG_OS_VERSION ", %s", fig_os_commit());
    snprintf(appsLine, sizeof appsLine, "%d", fig_app_count());              // (the names: Settings › Apps)
    extern const char *link_device_name(void);
    snprintf(nameLine, sizeof nameLine, "%s", link_device_name());
    snprintf(screenLine, sizeof screenLine, "%d \xC3\x97 %d px %s", FIG_W, FIG_H,
             board_caps() & BOARD_CAP_EMISSIVE ? "AMOLED, CO5300" : "IPS LCD, GC9A01");
    if (!diagLine) diagLine = heap_caps_calloc(1, DIAG_MAX, MALLOC_CAP_SPIRAM);
    ab.n = diagLine && board_diag(diagLine, DIAG_MAX) ? 7 : 6; ab.draw = about_item;
    ab.h[0] = FIG_LIST_HEADER_H; ab.w[0] = FIG_LIST_HEADER_W; ab.r0[0] = 0;
    for (int i = 1; i < ab.n; i++) {
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_LARGE, about_value(i), 358, i == 6 ? 16 : 4, FIG_TEXT_LEFT);
        ab.h[i] = (int16_t)(24 + 36 + 4 + (t ? t->box_h : 36) + 24); ab.w[i] = FIG_ROW_W; ab.r0[i] = FIG_RADIUS_L;
    }
    fig_list_reset(&ab, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}
static void about_step(float dt) { fig_list_step(&ab, dt); }
static void about_draw(const fig_xf_t *f, float a) { fig_list_draw(&ab, f, a); }
static bool about_drag(int p, int axis, float dx, float dy, float v) { return fig_list_drag(&ab, p, axis, dy); }
const fig_screen_t FIG_SCREEN_ABOUT = { .name = "about", .time = true, .enter = about_enter, .step = about_step, .draw = about_draw, .drag = about_drag };

// ----- Apps: every app; an app's own page (Use as watch face, for an app that can be the face; Open) -----

static rows_t *Ap;                        // the list (PSRAM)
static const fig_app_t *appRow[MAXROWS];
static const fig_app_t *appShown;          // the app page's
extern const fig_screen_t FIG_SCREEN_APP;
extern const fig_screen_t FIG_SCREEN_APP_NOTIFICATIONS;
extern const fig_screen_t FIG_SCREEN_APP_BADGE;

static void app_avatar(const fig_xf_t *f, float a, float cx, float cy, float size, void *ctx)
{
    const fig_app_t *app = ctx;
    fig__set_theme(fig_theme_for_seed(fig_app_seed(app)));
    const fig_theme_t *th = fig_theme();
    if (app->icon_image || app->draw_icon) fig_app_icon(f, a, app, cx, cy, size);
    else { fig_circle(f, cx, cy, size / 2, th->onPrimaryContainer, a); fig_icon(f, app->icon, cx, cy, size * 0.55f, th->primaryContainer, a); }
    fig__set_theme(NULL);
}
static void apps_enter(void)
{
    if (!Ap) Ap = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Ap) return;
    memset(Ap->kind, 0, sizeof Ap->kind);
    Ap->head = "Apps";
    int n = 1;
    const fig_app_t *fa = fig_face_app();
    for (int i = 0; i < fig_app_count() && n < MAXROWS; i++, n++) {
        const fig_app_t *a = fig_app_at(i);
        appRow[n] = a;
        Ap->b[n] = (fig_button_t){ .icon = -1, .draw_avatar = app_avatar, .ctx = (void *)a, .label = a->name, .sub = a == fa ? "Face" : NULL };
    }
    rows_layout(Ap, n);
}
static void apps_step(float dt) { if (Ap) fig_list_step(&Ap->L, dt); }
static void apps_draw(const fig_xf_t *f, float a) { if (Ap) fig_list_draw(&Ap->L, f, a); }
static void apps_press(float x, float y, bool d) { if (Ap) fig_list_press(&Ap->L, x, y, d); }
static void apps_tap(float x, float y)
{
    int i = Ap ? fig_list_hit(&Ap->L, x, y) : -1;
    if (i < 1 || i >= Ap->L.n) return;
    fig_sfx(FIG_SFX_CLICK);
    appShown = appRow[i];
    fig_nav_push(&FIG_SCREEN_APP, FIG_ENTER_PUSH);
}
static bool apps_drag(int p, int axis, float dx, float dy, float v) { return Ap ? fig_list_drag(&Ap->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_APPS = { .name = "apps", .time = true, .enter = apps_enter, .step = apps_step, .draw = apps_draw,
                                       .press = apps_press, .tap = apps_tap, .drag = apps_drag };

// ----- "Add a widget" (the home's last page): the apps with a tile; one opens its page settings -----
static rows_t *Wp;
static const fig_app_t *widgetRow[MAXROWS];
static void widgets_enter(void)
{
    if (!Wp) Wp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Wp) return;
    memset(Wp->kind, 0, sizeof Wp->kind);
    Wp->head = "Add a widget";
    int n = 1;
    for (int i = 0; i < fig_app_count() && n < MAXROWS; i++) {
        const fig_app_t *a = fig_app_at(i);
        if (!fig__home_can_page(a)) continue;
        int at = fig__home_tile_position(a);
        if (at) snprintf(Wp->sub[n], sizeof Wp->sub[n], "Page %d", at);
        else snprintf(Wp->sub[n], sizeof Wp->sub[n], "Not added");
        widgetRow[n] = a;
        Wp->b[n] = (fig_button_t){ .icon = -1, .draw_avatar = app_avatar, .ctx = (void *)a, .label = a->name, .sub = Wp->sub[n] };
        n++;
    }
    rows_layout(Wp, n);
}
static void widgets_step(float dt) { if (Wp) fig_list_step(&Wp->L, dt); }
static void widgets_draw(const fig_xf_t *f, float a) { if (Wp) fig_list_draw(&Wp->L, f, a); }
static void widgets_press(float x, float y, bool d) { if (Wp) fig_list_press(&Wp->L, x, y, d); }
static void widgets_tap(float x, float y)
{
    int i = Wp ? fig_list_hit(&Wp->L, x, y) : -1;
    if (i < 1 || i >= Wp->L.n) return;
    fig_sfx(FIG_SFX_CLICK);
    appShown = widgetRow[i];
    fig_nav_push(&FIG_SCREEN_APP_BADGE, FIG_ENTER_PUSH);
}
static bool widgets_drag(int p, int axis, float dx, float dy, float v) { return Wp ? fig_list_drag(&Wp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_ADD_WIDGET = { .name = "add widget", .time = true, .enter = widgets_enter, .step = widgets_step,
                                             .draw = widgets_draw, .press = widgets_press, .tap = widgets_tap, .drag = widgets_drag };

static rows_t *Pp;                        // an app's page
static int rowFace = -1, rowOpen = -1, rowNotifications = -1, rowBadge = -1;
static int8_t rowPerm[FIG_PERM_KINDS];
static void app_fill(void)
{
    const fig_app_t *a = appShown;
    memset(Pp->kind, 0, sizeof Pp->kind);
    Pp->head = a->name;
    int n = 1;
    rowFace = rowOpen = rowNotifications = rowBadge = -1;
    if (a->face_screen || a->face_draw) {
        bool on = fig_face_app() == a;
        rowFace = n;
        Pp->b[n++] = (fig_button_t){ .icon = -1, .label = "Use as face", .sub = on && !a->face_draw ? "Home opens it" : NULL, .trailing = on ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    for (int k = 0; k < FIG_PERM_KINDS; k++) {
        rowPerm[k] = -1;
        fig_perm_t v = fig_permission(a, (fig_perm_kind_t)k);
        if (v == FIG_PERM_ASK) continue;  // it asked: the answer, and the switch to change it
        const char *label, *allowed;
        int icon;
        fig__perm_kind((fig_perm_kind_t)k, &label, &allowed, &icon);
        rowPerm[k] = n;
        Pp->b[n++] = (fig_button_t){ .icon = icon, .label = label, .sub = v == FIG_PERM_ALLOWED ? allowed : "Not allowed",
                                     .trailing = v == FIG_PERM_ALLOWED ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    if (a->notification_sources) {
        uint32_t requested = a->notification_sources;
        uint32_t allowed = fig_notification_access(a);
        int total = 0, granted = 0;
        for (unsigned j = 0; j < 11; j++) { uint32_t bit = fig_notification_source_at(j); if (requested & bit) { total++; if (allowed & bit) granted++; } }
        rowNotifications = n;
        if (!granted) snprintf(Pp->sub[n], sizeof Pp->sub[n], "Blocked");
        else if (granted == total) snprintf(Pp->sub[n], sizeof Pp->sub[n], "All allowed");
        else snprintf(Pp->sub[n], sizeof Pp->sub[n], "%d of %d allowed", granted, total);
        Pp->b[n] = (fig_button_t){ .icon = FIG_ICON_NOTIFICATIONS, .label = "Notifications", .sub = Pp->sub[n] };
        n++;
    }
    if (a->on_open || a->on_notification) { rowOpen = n; Pp->b[n++] = (fig_button_t){ .icon = FIG_ICON_PLAY, .label = "Play" }; }
    if (fig__home_can_page(a)) {
        rowBadge = n;
        int at = fig__home_tile_position(a);
        if (at) snprintf(Pp->sub[n], sizeof Pp->sub[n], "Page %d", at);
        else snprintf(Pp->sub[n], sizeof Pp->sub[n], "Not added");
        Pp->b[n] = (fig_button_t){ .icon = FIG_ICON_GRID, .label = "Widget", .sub = Pp->sub[n] };
        n++;
    }
    Pp->L.n = n;
}
static void app_enter(void)
{
    if (!Pp) Pp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Pp || !appShown) return;
    app_fill();
    rows_layout(Pp, Pp->L.n);
}
static void app_step(float dt) { if (!Pp || !appShown) return; int n = Pp->L.n; app_fill(); if (Pp->L.n != n) rows_layout(Pp, Pp->L.n); fig_list_step(&Pp->L, dt); }
static void app_draw(const fig_xf_t *f, float a) { if (Pp && appShown) fig_list_draw(&Pp->L, f, a); }
static void app_press(float x, float y, bool d) { if (Pp) fig_list_press(&Pp->L, x, y, d); }
static void app_tap(float x, float y)
{
    int i = Pp ? fig_list_hit(&Pp->L, x, y) : -1;
    if (i < 1) return;
    fig_sfx(FIG_SFX_CLICK);
    if (i == rowFace) fig_face_app_set(appShown, fig_face_app() != appShown);   // the user's choice: no question asked
    else if (i == rowNotifications) fig_nav_push(&FIG_SCREEN_APP_NOTIFICATIONS, FIG_ENTER_PUSH);
    else if (i == rowBadge) fig_nav_push(&FIG_SCREEN_APP_BADGE, FIG_ENTER_PUSH);
    else if (i == rowOpen) { fig_nav_jump(NULL); if (appShown->on_open) { if (fig_nav_root() != appShown->face_screen) appShown->on_open(); } else if (appShown->on_notification) appShown->on_notification(NULL); }
    else for (int k = 0; k < FIG_PERM_KINDS; k++) if (i == rowPerm[k])
        fig__perm_set(appShown, (fig_perm_kind_t)k, fig_permission(appShown, (fig_perm_kind_t)k) == FIG_PERM_ALLOWED ? FIG_PERM_DENIED : FIG_PERM_ALLOWED);
}
static bool app_drag(int p, int axis, float dx, float dy, float v) { return Pp ? fig_list_drag(&Pp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_APP = { .name = "app settings", .time = true, .enter = app_enter, .step = app_step, .draw = app_draw,
                                      .press = app_press, .tap = app_tap, .drag = app_drag };


// ----- notification access: each app may ask for all sources or a declared subset -----
static rows_t *Napp;
static int notifyAllRow = -1;
static int notifySourceRow[11];
static void app_notifications_fill(void)
{
    if (!Napp || !appShown) return;
    memset(Napp->kind, 0, sizeof Napp->kind);
    Napp->head = "Notifications";
    int n = 1;
    uint32_t requested = appShown->notification_sources;
    uint32_t allowed = fig_notification_access(appShown);
    notifyAllRow = -1;
    for (unsigned j = 0; j < 11; j++) notifySourceRow[j] = -1;
    if (requested == FIG_NOTIFY_SOURCE_ALL) {
        notifyAllRow = n;
        Napp->b[n++] = (fig_button_t){ .icon = FIG_ICON_NOTIFICATIONS, .label = "All notifications",
            .sub = (allowed == requested) ? "Allowed" : allowed ? "Some allowed" : "Blocked",
            .trailing = (allowed == requested) ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    for (unsigned j = 0; j < 11; j++) {
        uint32_t bit = fig_notification_source_at(j);
        if (!(requested & bit)) continue;
        notifySourceRow[j] = n;
        Napp->b[n++] = (fig_button_t){ .icon = FIG_ICON_NOTIFICATIONS, .label = fig_notification_source_name(bit),
            .trailing = (allowed & bit) ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    }
    if (n == 1) {
        Napp->kind[n] = 2;
        Napp->b[n++].label = "This app hasn't requested notification access.";
    }
    rows_layout(Napp, n);
}
static void app_notifications_enter(void)
{
    if (!Napp) Napp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    app_notifications_fill();
}
static void app_notifications_step(float dt)
{
    if (!Napp || !appShown) return;
    fig_list_step(&Napp->L, dt);
}
static void app_notifications_draw(const fig_xf_t *f, float a) { if (Napp) fig_list_draw(&Napp->L, f, a); }
static void app_notifications_press(float x, float y, bool d) { if (Napp) fig_list_press(&Napp->L, x, y, d); }
static void app_notifications_tap(float x, float y)
{
    int i = Napp ? fig_list_hit(&Napp->L, x, y) : -1;
    if (i < 1 || !appShown) return;
    uint32_t requested = appShown->notification_sources;
    uint32_t allowed = fig_notification_access(appShown);
    fig_sfx(FIG_SFX_CLICK);
    if (i == notifyAllRow) allowed = (allowed == requested) ? 0 : requested;
    else for (unsigned j = 0; j < 11; j++) if (i == notifySourceRow[j]) {
        uint32_t bit = fig_notification_source_at(j);
        allowed = (allowed & bit) ? (allowed & ~bit) : (allowed | bit);
        break;
    }
    fig_notification_access_set(appShown, allowed);
    app_notifications_fill();
}
static bool app_notifications_drag(int p, int axis, float dx, float dy, float v)
{ return Napp ? fig_list_drag(&Napp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_APP_NOTIFICATIONS = { .name = "app notifications", .time = true,
    .enter = app_notifications_enter, .step = app_notifications_step, .draw = app_notifications_draw,
    .press = app_notifications_press, .tap = app_notifications_tap, .drag = app_notifications_drag };


// ----- an app's home tile page (Settings > Apps > app > Badge) -----
static rows_t *Bapp;
enum { BADGE_ADD = 1, BADGE_REMOVE, BADGE_REPLACE };             // its rows, in this order
static void app_badge_fill(void)
{
    if (!Bapp || !appShown) return;
    memset(Bapp->kind, 0, sizeof Bapp->kind);
    Bapp->head = "Widget";
    int current = fig__home_tile_position(appShown);
    int others = 0;
    while (fig__home_page_app(others + 1)) others++;
    if (current) { others--; snprintf(Bapp->sub[BADGE_ADD], sizeof Bapp->sub[0], "On page %d", current); }
    Bapp->b[BADGE_ADD] = (fig_button_t){ .icon = FIG_ICON_ADD, .label = "Add", .sub = current ? Bapp->sub[BADGE_ADD] : "After the last page" };
    Bapp->b[BADGE_REMOVE] = (fig_button_t){ .icon = FIG_ICON_REMOVE, .label = "Remove", .sub = current ? NULL : "Not added" };
    Bapp->b[BADGE_REPLACE] = (fig_button_t){ .icon = FIG_ICON_GRID, .label = "Replace", .sub = others > 0 ? "Pick a widget" : "No other widgets" };
    rows_layout(Bapp, BADGE_REPLACE + 1);
}
// ----- Replace: every other widget; a tap puts this app in its place -----
static rows_t *Rp;
static int replacePage[MAXROWS];
static void replace_enter(void)
{
    if (!Rp) Rp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    if (!Rp || !appShown) return;
    memset(Rp->kind, 0, sizeof Rp->kind);
    Rp->head = "Replace";
    int n = 1;
    const fig_app_t *on;
    for (int page = 1; (on = fig__home_page_app(page)) && n < MAXROWS; page++) {
        if (on == appShown) continue;
        snprintf(Rp->sub[n], sizeof Rp->sub[n], "Page %d", page);
        replacePage[n] = page;
        Rp->b[n] = (fig_button_t){ .icon = -1, .draw_avatar = app_avatar, .ctx = (void *)on, .label = on->name, .sub = Rp->sub[n] };
        n++;
    }
    rows_layout(Rp, n);
}
static void replace_step(float dt) { if (Rp) fig_list_step(&Rp->L, dt); }
static void replace_draw(const fig_xf_t *f, float a) { if (Rp) fig_list_draw(&Rp->L, f, a); }
static void replace_press(float x, float y, bool d) { if (Rp) fig_list_press(&Rp->L, x, y, d); }
static void replace_tap(float x, float y)
{
    int i = Rp ? fig_list_hit(&Rp->L, x, y) : -1;
    if (i < 1 || i >= Rp->L.n || !appShown) return;
    fig_sfx(FIG_SFX_CLICK);
    if (!fig__home_tile_replace(appShown, replacePage[i])) return;
    app_badge_fill();
    if (Pp) { app_fill(); rows_layout(Pp, Pp->L.n); }
    fig_nav_back();
}
static bool replace_drag(int p, int axis, float dx, float dy, float v) { return Rp ? fig_list_drag(&Rp->L, p, axis, dy) : false; }
static const fig_screen_t REPLACE = { .name = "replace widget", .time = true, .enter = replace_enter, .step = replace_step,
                                      .draw = replace_draw, .press = replace_press, .tap = replace_tap, .drag = replace_drag };

static void app_badge_enter(void)
{
    if (!Bapp) Bapp = heap_caps_calloc(1, sizeof(rows_t), MALLOC_CAP_SPIRAM);
    app_badge_fill();
}
static void app_badge_step(float dt)
{
    if (!Bapp || !appShown) return;
    fig_list_step(&Bapp->L, dt);
}
static void app_badge_draw(const fig_xf_t *f, float a) { if (Bapp) fig_list_draw(&Bapp->L, f, a); }
static void app_badge_press(float x, float y, bool d) { if (Bapp) fig_list_press(&Bapp->L, x, y, d); }
static void app_badge_tap(float x, float y)
{
    int i = Bapp ? fig_list_hit(&Bapp->L, x, y) : -1;
    if (i < 1 || !appShown) return;
    int current = fig__home_tile_position(appShown), pages = 0;
    while (fig__home_page_app(pages + 1)) pages++;
    bool done = false;
    if (i == BADGE_ADD && !current) done = fig__home_tile_position_set(appShown, pages + 1);
    else if (i == BADGE_REMOVE && current) done = fig__home_tile_remove(appShown);
    else if (i == BADGE_REPLACE && pages > (current ? 1 : 0)) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&REPLACE, FIG_ENTER_PUSH); return; }
    if (!done) return;
    fig_sfx(FIG_SFX_CLICK);
    app_badge_fill();
    if (Pp) { app_fill(); rows_layout(Pp, Pp->L.n); }
}
static bool app_badge_drag(int p, int axis, float dx, float dy, float v)
{ return Bapp ? fig_list_drag(&Bapp->L, p, axis, dy) : false; }
const fig_screen_t FIG_SCREEN_APP_BADGE = { .name = "app badge", .time = true,
    .enter = app_badge_enter, .step = app_badge_step, .draw = app_badge_draw,
    .press = app_badge_press, .tap = app_badge_tap, .drag = app_badge_drag };
