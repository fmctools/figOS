// Permissions and the microphone (fig_perm.h). Answers are kept in the secret store ("pm" + a hash of the app id +
// the kind), which the settings API and apps can't reach, so an app can't grant itself the mic.
#include "fig_os.h"
#include "fig_perm.h"
#include "fig_perm_int.h"
#include "fig_wasm.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "fig_dialog.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "figos.h"
#include "secret.h"
#include "widgets.h"

static const char *TAG = "perm";

typedef struct {
    const fig_app_t *owner;              // recording now for this app
    double t0;
    bool live_was;                       // for fig__mic_changed
    bool asking;
    const fig_app_t *ask_app;
    fig_perm_kind_t ask_kind;
    void (*answer)(bool, void *);
    void *ctx;
    struct { const fig_app_t *app; uint8_t kind, v; } cache[FIG_APPS_MAX * FIG_PERM_KINDS];   // answers read once (Settings reads them every frame)
    int ncache;
    bool speech;                         // fig_mic_speech: the last recording stopped had speech in it
} perm_t;
static perm_t *P;                        // PSRAM (statics are internal RAM)
static perm_t *pm(void) { if (!P) P = heap_caps_calloc(1, sizeof *P, MALLOC_CAP_SPIRAM); return P; }

// what each kind is called, asked and shown as (Settings › Apps › the app too: fig__perm_kind)
static const struct { const char *what, *ask, *text, *label, *allowed; int icon; } KINDS[FIG_PERM_KINDS] = {
    [FIG_PERM_MIC] = { "microphone", "Allow %s to use the microphone?", "Only while you ask it to, with the mic shown at the top.",
                       "Microphone", "Allowed while you use it", FIG_ICON_MIC },
    [FIG_PERM_HEALTH] = { "health data", "Allow %s to read health data?",
                          "Heart rate, activity, oxygen, stress and sleep.", "Health data", "Allowed",
                          FIG_ICON_WATCH },
    [FIG_PERM_LOCATION] = { "location", "Allow %s to use your location?", "From the GPS, while it's open or tracking an activity.", "Location",
                            "Allowed while you use it", FIG_ICON_LOCATION },
};
void fig__perm_kind(fig_perm_kind_t kind, const char **label, const char **allowed, int *icon)
{
    *label = KINDS[kind].label; *allowed = KINDS[kind].allowed; *icon = KINDS[kind].icon;
}

static void key_of(const fig_app_t *app, fig_perm_kind_t kind, char k[16])
{
    uint32_t h = 2166136261u;                                   // FNV-1a of the app id
    for (const char *c = app->id; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    snprintf(k, 16, "pm%08x%c", (unsigned)h, "mhl"[kind]);
}

static fig_perm_t kept(const fig_app_t *app, fig_perm_kind_t kind)       // the user's answer; ASK: none
{
    perm_t *p = pm();
    for (int i = 0; p && i < p->ncache; i++) if (p->cache[i].app == app && p->cache[i].kind == kind) return (fig_perm_t)p->cache[i].v;
    char k[16];
    key_of(app, kind, k);
    uint8_t v = 0;
    fig_perm_t r = secret_get(k, &v, 1) == 1 && (v == FIG_PERM_ALLOWED || v == FIG_PERM_DENIED) ? (fig_perm_t)v : FIG_PERM_ASK;
    if (p && p->ncache < (int)(sizeof p->cache / sizeof p->cache[0])) { p->cache[p->ncache].app = app; p->cache[p->ncache].kind = (uint8_t)kind; p->cache[p->ncache].v = (uint8_t)r; p->ncache++; }
    return r;
}

// A built-in app made for health data (its .needs) has it without a question: it came with the system. The switch in
// Settings › Apps still turns it off. An installed app always asks.
static bool builtin_health(const fig_app_t *app) { return app->needs & (FIG_HW_HEART | FIG_HW_HEALTH) && !fig__wasm_is(app); }
fig_perm_t fig_permission(const fig_app_t *app, fig_perm_kind_t kind)
{
    if (!app || kind < 0 || kind >= FIG_PERM_KINDS) return FIG_PERM_DENIED;
    fig_perm_t r = kept(app, kind);
    return r == FIG_PERM_ASK && kind == FIG_PERM_HEALTH && builtin_health(app) ? FIG_PERM_ALLOWED : r;
}

void fig__perm_set(const fig_app_t *app, fig_perm_kind_t kind, fig_perm_t v)
{
    char k[16];
    key_of(app, kind, k);
    uint8_t b = (uint8_t)v;
    bool ok = v == FIG_PERM_ASK ? secret_erase(k) : secret_set(k, &b, 1);
    perm_t *p = pm();
    for (int i = 0; p && i < p->ncache; i++) if (p->cache[i].app == app && p->cache[i].kind == kind) p->cache[i].v = (uint8_t)v;
    if (!ok) ESP_LOGW(TAG, "couldn't keep %s's answer", app->name);
    if (kind == FIG_PERM_MIC && v != FIG_PERM_ALLOWED && P && P->owner == app) { audio_rec_stop(&(size_t){ 0 }); P->owner = NULL; }   // revoked: off now
    // (health and location: core/watch.c drops a revoked app's hold on its next frame)
    ESP_LOGI(TAG, "%s: %s %s", app->name, KINDS[kind].what, v == FIG_PERM_ALLOWED ? "allowed" : v == FIG_PERM_DENIED ? "not allowed" : "will ask");
}

static void answered(bool yes)
{
    perm_t *p = pm();
    p->asking = false;
    if (p->ask_app) fig__perm_set(p->ask_app, p->ask_kind, yes ? FIG_PERM_ALLOWED : FIG_PERM_DENIED);
    if (p->answer) p->answer(yes, p->ctx);
}
static void ask_yes(void *c) { (void)c; fig_sfx(FIG_SFX_CLICK); answered(true); }
static void ask_no(void *c) { (void)c; fig_sfx(FIG_SFX_CLICK); answered(false); }
static void ask_swiped(void *c)          // not an answer: asked again next time
{
    (void)c;
    perm_t *p = pm();
    p->asking = false;
    if (p->answer) p->answer(false, p->ctx);
}

void fig_permission_request(const fig_app_t *app, fig_perm_kind_t kind, void (*answer)(bool, void *), void *ctx)
{
    perm_t *p = pm();
    fig_perm_t v = fig_permission(app, kind);
    if (v != FIG_PERM_ASK || !p) { if (answer) answer(v == FIG_PERM_ALLOWED, ctx); return; }
    if (p->asking) { if (answer) answer(false, ctx); return; }
    p->asking = true; p->ask_app = app; p->ask_kind = kind; p->answer = answer; p->ctx = ctx;
    char title[96];
    snprintf(title, sizeof title, KINDS[kind].ask, app->name);
    fig_alert_open(&(fig_alert_t){ .app = app, .icon = KINDS[kind].icon, .title = title, .text = KINDS[kind].text,
                                   .on_confirm = ask_yes, .on_dismiss = ask_no, .on_swiped = ask_swiped });
}

// one of app's screens is on top, the screen on, nothing over it
static bool in_front(const fig_app_t *app)
{
    const fig_screen_t *top = fig_nav_top();
    return app && top && top->app == app && !fig_locked();
}

bool fig_mic_start(const fig_app_t *app)
{
    perm_t *p = pm();
    if (!p || fig_permission(app, FIG_PERM_MIC) != FIG_PERM_ALLOWED || !in_front(app) || p->owner || audio_recording()) return false;
    audio_rec_start(false);
    p->owner = app;
    p->t0 = fig_now();
    ESP_LOGI(TAG, "%s: microphone on", app->name);
    return true;
}

// Voice activity (API 1.14): 20 ms frames' energy in dBFS against the clip's own floor (its quietest 15 %). Speech is a
// frame 12 dB over that floor and over −45 dBFS (the level meter's zero); a clip holds speech when 10 such frames
// (200 ms) do. A silent clip, a tap on the glass or the room's hum doesn't pass; a word said at arm's length does.
#define VAD_FRAME 320                    // 20 ms at 16 kHz
#define VAD_MAX_FRAMES 1500              // 30 s
bool fig__mic_speech_in(const int16_t *pcm, size_t n)
{
    if (!pcm || n < VAD_FRAME * 15) return false;                     // under 0.3 s: nothing said
    size_t nf = n / VAD_FRAME;
    if (nf > VAD_MAX_FRAMES) nf = VAD_MAX_FRAMES;
    uint8_t hist[96] = { 0 };            // frames per dB, −96…−1 dBFS (index −dB − 1, clamped)
    int8_t *db = heap_caps_malloc(nf, MALLOC_CAP_SPIRAM);
    if (!db) return true;                // (can't tell: keep it)
    for (size_t f = 0; f < nf; f++) {
        const int16_t *s = pcm + f * VAD_FRAME;
        float sum = 0;
        for (int i = 0; i < VAD_FRAME; i++) sum += (float)s[i] * s[i];
        float d = 10 * log10f(sum / VAD_FRAME / (32768.0f * 32768.0f) + 1e-10f);
        int k = d < -96 ? -96 : d > -1 ? -1 : (int)lrintf(d);
        db[f] = (int8_t)k;
        if (hist[-k - 1] < 255) hist[-k - 1]++;
    }
    int floorDb = -96;                   // the 15th percentile, from the quiet end
    for (int k = 96, acc = 0; k >= 1; k--) { acc += hist[k - 1]; if (acc >= (int)(nf * 15 / 100) + 1) { floorDb = -k; break; } }
    int gate = floorDb + 12 > -45 ? floorDb + 12 : -45, voiced = 0;
    for (size_t f = 0; f < nf; f++) if (db[f] >= gate) voiced++;
    heap_caps_free(db);
    ESP_LOGI(TAG, "voice activity: %d of %u frames over %d dBFS (floor %d)", voiced, (unsigned)nf, gate, floorDb);
    return voiced >= 10;
}

const int16_t *fig_mic_stop(const fig_app_t *app, size_t *n)
{
    *n = 0;
    if (!P || P->owner != app) return NULL;
    P->owner = NULL;
    ESP_LOGI(TAG, "%s: microphone off", app->name);
    const int16_t *pcm = audio_rec_stop(n);
    P->speech = fig__mic_speech_in(pcm, *n);
    return pcm;
}

bool fig_mic_speech(void) { return P && P->speech; }

bool fig_mic_live(void) { return P && P->owner; }
float fig_mic_level(void) { return fig_mic_live() ? audio_level() : 0; }
float fig_mic_seconds(void) { return fig_mic_live() ? (float)(fig_now() - P->t0) : 0; }

void fig__mic_frame(void)
{
    if (!P || !P->owner || in_front(P->owner)) return;
    // its app went away from the front (or the screen locked): nothing records in the background
    size_t n;
    audio_rec_stop(&n);
    ESP_LOGI(TAG, "%s: microphone off (the app isn't in front any more; %u samples dropped)", P->owner->name, (unsigned)n);
    P->owner = NULL;
}

bool fig__mic_changed(void)
{
    bool live = fig_mic_live();
    if (!P || live == P->live_was) return false;
    P->live_was = live;
    return true;
}

// a capsule at 12 o'clock on the rim: success green, the mic glyph, over every layer (Android's privacy indicator)
bool fig__mic_draw(void)
{
    if (!fig_mic_live()) return false;
    const fig_theme_t *th = fig_theme();
    fig_xf_t f = { .k = 1 };
    fig_rrect(&f, 233 - 30, 10, 60, 32, 16, th->success, 1);
    fig_icon(&f, FIG_ICON_MIC, 233, 26, 24, th->onSuccess, 1);
    return true;
}
