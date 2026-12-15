// The recovery screens (sys/recovery.h): safe mode (the root when it's on), a reset's progress (the root while one
// runs), and Settings › System (restart in safe mode, apps turned off after crashes, the three resets). Drawn with the
// toolkit and the fonts inside the firmware image only: nothing here reads the store, an asset bank or the network.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "fig_os.h"
#include "fig_dialog.h"
#include "esp_heap_caps.h"
#include "figos.h"
#include "fig_list.h"
#include "recovery.h"
#include "settings.h"
#include "widgets.h"

#define MAXROWS 20
enum { K_BUTTON, K_SUB, K_NOTE };
enum { A_NONE, A_RESTART, A_SAFE, A_UNQ, A_RESET_NET, A_RESET_APPS, A_RESET_ALL, A_RESET_RETRY, A_RESET_CANCEL };
typedef struct {
    fig_list_t L;
    fig_button_t b[MAXROWS];
    int kind[MAXROWS], act[MAXROWS];
    char text[MAXROWS][96];
    char id[MAXROWS][RECOVERY_ID];
    const char *head;
    int n;
} rows_t;

static void rows_item(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    rows_t *R = L->ctx;
    if (i == 0) { fig_list_header(f, a, R->head, w / 2, 32); return; }
    if (R->kind[i] == K_SUB) { fig_list_subheader(f, a, R->text[i], 28, 32); return; }
    if (R->kind[i] == K_NOTE) {
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, R->text[i], w - 48, 4, FIG_TEXT_CENTER), f, 24, 10, fig_theme()->onSurfaceVariant, a);
        return;
    }
    fig_button_draw(f, a, &R->b[i], 0, 0, w, h, r, 1, pressed);
}

static int add(rows_t *R, int kind, const char *text, int icon, const char *sub, int act)
{
    if (R->n >= MAXROWS) return -1;
    int i = R->n++;
    R->kind[i] = kind; R->act[i] = act;
    snprintf(R->text[i], sizeof R->text[i], "%s", text);
    if (kind == K_BUTTON) R->b[i] = (fig_button_t){ .icon = icon, .label = R->text[i], .sub = sub, .trailing = FIG_TRAIL_NONE };
    return i;
}

/// A note's row: its text (4 lines at most) and 10 px above and below (112 at least); a 4-line note ran out of a 112 px row
static int16_t note_h(const char *text)
{
    const fig_text_layer_t *l = fig_text_layer(&FIG_TYPE_BODY_SMALL, text, 340 - 48, 4, FIG_TEXT_CENTER);
    int h = l ? (int)ceilf(l->box_h) + 20 : 112;
    return (int16_t)(h > 112 ? h : 112);
}

static void layout(rows_t *R)
{
    R->L.n = R->n; R->L.draw = rows_item; R->L.ctx = R;
    R->L.h[0] = FIG_LIST_HEADER_H; R->L.w[0] = FIG_LIST_HEADER_W; R->L.r0[0] = 0;
    for (int i = 1; i < R->n; i++) {
        R->L.w[i] = R->kind[i] == K_NOTE ? 340 : FIG_ROW_W;
        R->L.r0[i] = R->kind[i] == K_BUTTON ? FIG_RADIUS_L : 0;
        R->L.h[i] = R->kind[i] == K_SUB ? 80 : R->kind[i] == K_NOTE ? note_h(R->text[i]) : (int16_t)fig_button_height(&R->b[i], FIG_ROW_W);
    }
    fig_list_reset(&R->L, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false);
}

static const char *app_name(const char *id)
{
    extern const fig_app_t *fig__app_any(const char *id);
    const fig_app_t *a = fig__app_any(id);
    return a ? a->name : id;
}

/// The rows both screens share: the apps turned off, then the resets.
static void common_rows(rows_t *R)
{
    for (int k = 0; k < recovery_quarantine_count(); k++) {
        const char *id = recovery_quarantine_at(k);
        char t[64];
        snprintf(t, sizeof t, "Turn on %s", app_name(id));
        int i = add(R, K_BUTTON, t, FIG_ICON_APPS, "Turned off after crashes", A_UNQ);
        if (i >= 0) snprintf(R->id[i], sizeof R->id[i], "%s", id);
    }
    add(R, K_SUB, "Reset", 0, NULL, A_NONE);
    if (!settings_failure()[0]) {                   // (unreadable settings: only a factory reset can clear them)
        add(R, K_BUTTON, "Reset network", FIG_ICON_WIFI_OFF, "Forgets Wi-Fi", A_RESET_NET);
        add(R, K_BUTTON, "Reset app data", FIG_ICON_APPS, "Keeps Wi-Fi and pairings", A_RESET_APPS);
    }
    add(R, K_BUTTON, "Factory reset", FIG_ICON_RESTART, "Erases everything", A_RESET_ALL);
}

// ----- confirming a reset -----

static void reset_now(void *ctx)
{
    if (fig_reset_start((fig_reset_t)(intptr_t)ctx)) return;      // (it restarts)
    fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = "Couldn't start the reset",
        .text = "This device has no system record: its partition table is older than this firmware's. Flash figOS again over USB.", .dismiss_only = true });
}
static void reset_retry(void *ctx) { (void)ctx; recovery_reset_resolve(true); }
static void reset_cancel(void *ctx) { (void)ctx; recovery_reset_resolve(false); }
static void factory_second(void *ctx)
{
    (void)ctx;
    fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_RESTART, .title = "Erase everything?",
        .text = "Settings, Wi-Fi, apps' data, pairings with computers and notes not yet on your Mac are erased. This can't be undone.",
        .on_confirm = reset_now, .ctx = (void *)(intptr_t)FIG_RESET_FACTORY });
}
static void restart_now(void *ctx) { (void)ctx; fig_sfx(FIG_SFX_CLICK); fig_restart_safe(false); }
static void safe_now(void *ctx) { (void)ctx; fig_restart_safe(true); }
static void unq_now(void *ctx) { recovery_unquarantine((const char *)ctx); fig_restart_safe(false); }
static char unqId[RECOVERY_ID];

static void act(rows_t *R, int i)
{
    switch (R->act[i]) {
    case A_RESTART:                                  // asked first: a drag that lands as a tap mustn't restart it
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_RESTART, .title = "Restart normally?",
            .text = "It leaves safe mode and starts the apps again.", .on_confirm = restart_now });
        break;
    case A_SAFE:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_RESTART, .title = "Restart in safe mode?",
            .text = "Only the system starts: no apps, Wi-Fi or Link. Restart from there to leave it.",
            .on_confirm = safe_now });
        break;
    case A_UNQ:
        snprintf(unqId, sizeof unqId, "%s", R->id[i]);
        {
            char t[96];
            snprintf(t, sizeof t, "Turn %s back on?", app_name(unqId));
            fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_APPS, .title = t,
                .text = "It was turned off because it crashed twice. It starts after a restart.",
                .on_confirm = unq_now, .ctx = unqId });
        }
        break;
    case A_RESET_NET:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_WIFI_OFF, .title = "Reset network?",
            .text = "Wi-Fi networks are forgotten. Apps, their data and pairings stay. It restarts.",
            .on_confirm = reset_now, .ctx = (void *)(intptr_t)FIG_RESET_NETWORK });
        break;
    case A_RESET_APPS:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_APPS, .title = "Reset app data?",
            .text = "Every app's data and settings are erased. Wi-Fi, pairings and the device's settings stay. It restarts.",
            .on_confirm = reset_now, .ctx = (void *)(intptr_t)FIG_RESET_APP_DATA });
        break;
    case A_RESET_ALL:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_RESTART, .title = "Factory reset?",
            .text = "It goes back to how it came: nothing you set or saved is kept.", .on_confirm = factory_second });
        break;
    case A_RESET_RETRY:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_RESTART, .title = "Try the reset again?",
            .text = "It stopped with an error. It starts again where it stopped.", .on_confirm = reset_retry });
        break;
    case A_RESET_CANCEL:
        fig_alert_open(&(fig_alert_t){ .icon = FIG_ICON_CLOSE, .title = "Cancel the reset?",
            .text = "What it already erased stays erased; the rest is kept.", .on_confirm = reset_cancel });
        break;
    default: break;
    }
}

// ----- safe mode -----

static rows_t *Sf;
static void safe_enter(void)
{
    if (!Sf) Sf = heap_caps_calloc(1, sizeof *Sf, MALLOC_CAP_SPIRAM);
    if (!Sf) return;
    Sf->n = 1; Sf->head = "Safe mode";
    char t[96];
    snprintf(t, sizeof t, "%s. Apps, Wi-Fi and Link are off.", recovery_why()[0] ? recovery_why() : "Safe mode");
    add(Sf, K_NOTE, t, 0, NULL, A_NONE);
    if (recovery_reset_pending()) {
        add(Sf, K_BUTTON, "Try the reset again", FIG_ICON_RESTART, "It stopped with an error", A_RESET_RETRY);
        add(Sf, K_BUTTON, "Cancel the reset", FIG_ICON_CLOSE, "Keep what's left", A_RESET_CANCEL);
    }
    add(Sf, K_BUTTON, "Restart", FIG_ICON_RESTART, "Start normally", A_RESTART);
    common_rows(Sf);
    snprintf(t, sizeof t, "Last restart: %s.", recovery_last_boot());
    add(Sf, K_NOTE, t, 0, NULL, A_NONE);
    layout(Sf);
}
static void safe_step(float dt) { if (Sf) fig_list_step(&Sf->L, dt); }
static void safe_draw(const fig_xf_t *f, float a) { if (Sf) fig_list_draw(&Sf->L, f, a); }
static void safe_press(float x, float y, bool d) { if (Sf) fig_list_press(&Sf->L, x, y, d); }
static void safe_tap(float x, float y) { if (!Sf) return; int i = fig_list_hit(&Sf->L, x, y); if (i > 0) act(Sf, i); }
static bool safe_drag(int p, int axis, float dx, float dy, float v) { return Sf && fig_list_drag(&Sf->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_SAFE = { .name = "safe-mode", .time = true, .enter = safe_enter, .step = safe_step,
    .draw = safe_draw, .press = safe_press, .tap = safe_tap, .drag = safe_drag };

// ----- Settings › System -----

static rows_t *Sy;
static void system_enter(void)
{
    if (!Sy) Sy = heap_caps_calloc(1, sizeof *Sy, MALLOC_CAP_SPIRAM);
    if (!Sy) return;
    Sy->n = 1; Sy->head = "System";
    add(Sy, K_BUTTON, "Restart in safe mode", FIG_ICON_RESTART, "No apps, for when one misbehaves", A_SAFE);
    common_rows(Sy);
    char t[96];
    snprintf(t, sizeof t, "Last restart: %s.", recovery_last_boot());
    add(Sy, K_NOTE, t, 0, NULL, A_NONE);
    layout(Sy);
}
static void system_step(float dt) { if (Sy) fig_list_step(&Sy->L, dt); }
static void system_draw(const fig_xf_t *f, float a) { if (Sy) fig_list_draw(&Sy->L, f, a); }
static void system_press(float x, float y, bool d) { if (Sy) fig_list_press(&Sy->L, x, y, d); }
static void system_tap(float x, float y) { if (!Sy) return; int i = fig_list_hit(&Sy->L, x, y); if (i > 0) { fig_sfx(FIG_SFX_CLICK); act(Sy, i); } }
static bool system_drag(int p, int axis, float dx, float dy, float v) { return Sy && fig_list_drag(&Sy->L, p, axis, dy); }
const fig_screen_t FIG_SCREEN_SYSTEM = { .name = "system", .time = true, .enter = system_enter, .step = system_step,
    .draw = system_draw, .press = system_press, .tap = system_tap, .drag = system_drag };

// ----- a reset under way -----

static float progress;
void fig__reset_progress(float p) { progress = p; }
static void resetting_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    fig_gfx_arc(FIG_X(f, 233), FIG_Y(f, 233), 200 * f->k, 10 * f->k, -1.5708f, 4.7124f, th->track, a);
    if (progress > 0.001f) fig_gfx_arc(FIG_X(f, 233), FIG_Y(f, 233), 200 * f->k, 10 * f->k, -1.5708f, -1.5708f + 6.2832f * progress, th->primary, a);
    const char *err = recovery_reset_error();
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, err[0] ? "Reset stopped" : "Resetting", f, 233, 190, err[0] ? th->error : th->onSurface, a);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, err[0] ? err : "Don't turn it off. It restarts when it's done.", 300, 4, FIG_TEXT_CENTER), f, 83, 240,
              th->onSurfaceVariant, a);
}
const fig_screen_t FIG_SCREEN_RESETTING = { .name = "resetting", .time = false, .draw = resetting_draw };
