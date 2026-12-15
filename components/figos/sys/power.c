// The power menu (nav-model §1: the bottom button's hold): an AlertDialog with three buttons in its content block,
// Change face, Restart and Turn off (the Material icons), and Cancel as the EdgeButton at the bottom. Change face is the
// way out that always works: the bottom button is the OS's, so the picker is reached even when an app is the face and
// takes every touch (fig__face_change). A choice shows a ConfirmationDialog ("Restarting",
// "Turning off") for a moment, then esp_restart() or the AXP2101's power-off (board_power_off). Turned off, the board
// comes back with a press of the top (PWR) key.
#include <math.h>

#include "fig_os.h"
#include "fig_hw.h"
#include "fig_dialog.h"
#include "esp_system.h"
#include "figos.h"
#include "widgets.h"

static enum { PW_NONE, PW_RESTART, PW_OFF } pending;
static double at;
static bool open_;

// the three buttons: 340 × 76 stadiums, centred, from y 64 to 308 (their round ends inside the glass), above the EdgeButton
#define NB 3
#define BX 63
#define BW 340
#define BH 76
static float btn_y(int i, float top) { return top + i * (BH + 8); }

static int btn_at(float x, float y, float top)
{
    for (int i = 0; i < NB; i++)
        if (x >= BX && x < BX + BW && y >= btn_y(i, top) && y < btn_y(i, top) + BH) return i;
    return -1;
}

static float content_top(void) { return 64; }

static void draw_content(const fig_xf_t *f, float a, float top, float scroll, void *ctx)
{
    float px, py;
    int down = fig_alert_pressed(&px, &py) ? btn_at(px, py, top) : -1;
    static const char *labels[NB] = { "Change face", "Restart", "Turn off" };
    static const char *safeLabels[NB] = { "Leave safe mode", "Restart", "Turn off" };
    extern bool fig_safe_mode(void);
    const char *const *L = fig_safe_mode() ? safeLabels : labels;
    static const int icons[NB] = { FIG_ICON_WATCH, FIG_ICON_RESTART, FIG_ICON_POWER };
    (void)top;                                   // (laid out from content_top: three don't fit the centred block)
    top = content_top();
    bool noOff = !fig_has(FIG_HW_POWER_OFF);     // (the CrowPanel runs while it has 5 V: Lock instead of Turn off)
    for (int i = 0; i < NB; i++) {
        fig_button_t b = { .icon = i == 0 && fig_safe_mode() ? FIG_ICON_RESTART : i == 2 && noOff ? FIG_ICON_LOCK : icons[i],
                           .label = i == 2 && noOff ? "Lock" : L[i], .kind = i == 2 ? FIG_BTN_FILLED : FIG_BTN_TONAL };
        fig_button_draw(f, a, &b, BX, btn_y(i, top), BW, BH, BH / 2, 1, down == i);
    }
}

static void close_menu(void *ctx) { open_ = false; }

static void content_tap(float x, float y, void *ctx)
{
    int i = btn_at(x, y, content_top());
    if (i < 0) return;
    fig_sfx(FIG_SFX_CLICK);
    extern bool fig_safe_mode(void);
    extern void fig_restart_safe(bool on);
    if (i == 0 && fig_safe_mode()) { open_ = false; fig_restart_safe(false); return; }   // safe mode: out of it, the streak cleared
    if (i == 0) { open_ = false; fig__face_change(); return; }   // closes the menu, then home and the picker
    if (i == 2 && !fig_has(FIG_HW_POWER_OFF)) { extern void fig__lock_now(void); open_ = false; fig_alert_close(); fig__lock_now(); return; }
    pending = i == 2 ? PW_OFF : PW_RESTART;
    at = fig_now() + 1.2;
    open_ = false;
    fig_confirm_show(true, i == 2 ? "Turning off" : "Restarting", NULL);
}

void fig_power_menu(void)
{
    if (open_ && fig_alert_up()) return;
    // an app's alert (an approval) is put away unanswered, as a swipe would: it stays pending in the app
    if (!open_) fig_alert_put_away();
    fig_dialogs_close_now();
    open_ = true;
    fig_alert_t A = { .app = NULL, .icon = -1, .content_h = NB * BH + (NB - 1) * 8, .draw_content = draw_content, .dismiss_only = true,
                      .on_content_tap = content_tap, .on_dismiss = close_menu, .on_swiped = close_menu };
    fig_alert_open(&A);
}

bool fig_power_menu_up(void) { return open_ && fig_alert_up(); }
void fig_power_menu_close(void) { if (fig_power_menu_up()) fig_alert_close(); open_ = false; }

/// The frame loop, every frame: runs a chosen restart or power-off once its confirmation has shown.
void fig_power_step(void)
{
    if (!pending || fig_now() < at) return;
    int p = pending;
    pending = PW_NONE;
    if (p == PW_OFF) board_power_off();
    else esp_restart();
}
