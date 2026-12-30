// Installed apps: WebAssembly modules run by WAMR (components/wamr), installed from a computer into the store, each in
// a sandbox (design/os/installable-apps.md; the app's side: tools/wasm/figos_app.h, ABI 1).
//
//   - An installed app is an ordinary fig_app_t in the OS's list (the launcher, Settings › Apps), with one screen. Its
//     callbacks are trampolines (one set per slot) into the module's exports.
//   - Every pointer the app hands the OS comes as (pointer, length) and WAMR checks the whole range against the app's
//     linear memory before the host function runs ("*~" in the signatures): a bad one is a trap, never a read outside.
//   - A trap (an access out of bounds, `unreachable`, the operand stack, a callback past FIG_BUDGET_MS or its
//     instructions) ends the call; on the next frame the app's screen closes, the instance goes, and a notification
//     says why. The OS runs on. The next open starts the app fresh.
//   - The runtime, the modules, their linear memory and their operand stacks are in PSRAM (wasm_alloc, and WAMR's
//     os_mmap on the board); internal RAM holds this file's few statics.
//
// Storage (power loss at any moment): the module's bytes are chunks under keys "c.ID.GEN.N" of the system owner
// "figos.apps", written first; the manifest "a.ID" (which names GEN, the size and the CRC) is one record, written last.
// An app is listed only through its manifest, so a cut before it leaves chunks no manifest names: swept at the next
// boot, never listed or run. A reinstall writes a new GEN and switches the manifest in one record; the old chunks go
// after (or at the next boot's sweep). Loading checks the size and the CRC: a damaged module is never run.
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "audio.h"
#include "esp_timer.h"
#include "fig_os.h"
#include "fig_clock.h"
#include "fig_perm_int.h"
#include "fig_store_int.h"
#include "figos.h"
#include "fig_icons.h"
#include "fig_wasm.h"
#include "recents.h"
#include "face.h"
#include "recovery.h"
#include "settings.h"
#include "store.h"
#include "text.h"
#include "wasm_export.h"

static const char *TAG = "apps";

#define OWNER "figos.apps"                 // the store's owner of every module and manifest
#define OWNER_QUOTA (4u * 1024 * 1024)     // all installed modules together
#define CHUNK FSTORE_VALUE_MAX             // a chunk: one record
#define STACK (8 * 1024)                   // an app's operand stack (PSRAM)
#define BUDGET_MS 250                      // figos_app.h FIG_BUDGET_MS
#define BUDGET_OPS 1500000                 // figos_app.h FIG_BUDGET_OPS
#define MEM_PAGES_MAX 4                    // its linear memory, at most (64 KB pages): 256 KB
#define SNAP_MAX (96 * 1024)              // a suspended app's memory, packed: more than this and it starts again
#define IDLE_UNLOAD_S 30.0                 // an app with no frame() export is unloaded this long after its screen went
#define FACE_UNLOAD_S 1.0                  // a face the picker no longer draws: only the ones that show stay loaded

// ----- the app's exports (ABI 1) -----
enum { X_ENTER, X_STEP, X_DRAW, X_TAP, X_PRESS, X_DRAG, X_TOP_PRESS, X_FRAME, X_EDGE_TAP, X_START,
       X_ROTARY, X_MENU_COUNT, X_MENU_ITEM, X_MENU_PICK, X_FACE, X_FACE_DRAW, X_FACE_AOD, X_FACE_MOVING, X_LIST_ROW, X_LIST_TAP,
       X_TILE_DRAW, X_TILE_TAP, NX };
static const char *const XNAME[NX] = { "enter", "step", "draw", "tap", "press", "drag", "top_press", "frame", "edge_tap", "start",
                                         "rotary", "menu_count", "menu_item", "menu_pick", "face", "face_draw", "face_aod", "face_moving", "list_row", "list_tap",
                                         "tile_draw", "tile_tap" };
// each export's signature (i i32, f f32): its parameters, then its results after the ':'. WAMR writes an export's results
// into the call's argv whatever the caller expects, so a module whose exports differ is refused, never called.
static const char *const XSIG[NX] = { ":", "f:", ":", "ff:", "ffi:", "iifff:i", ":i", "f:", ":", ":",
                                        "i:i", "i:i", "ii:i", "ii:", ":", ":", ":", ":", "ifffi:", "i:",
                                        ":", ":" };

typedef struct {
    uint32_t magic;                        // 'FWA1'
    uint32_t gen, size, crc;
    uint32_t seed;
    int16_t icon;                          // FIG_ICON_*
    uint8_t bg;                            // BG_RUN, BG_TILE (a bit here: an older figOS still reads the record after a rollback)
    char id[FIG_WASM_ID_MAX + 1];
    char name[24];
    uint8_t face;                          // it exports face_draw(): a watch face (a record from before it: 0, its padding); 2: and no draw(), a face only
    uint32_t version;                      // the store's build number (a WP2A header's u32 at 0x20); 0: none given
} manifest_t;                              // (appended: a record written before it is shorter, and reads as version 0)
#define MAGIC 0x31415746u
#define BG_RUN 1                           // it exports frame() or start(): loaded at boot, not only when opened
#define BG_TILE 2                          // it exports tile_draw(): a page right of the face
#define MANIFEST_V0 offsetof(manifest_t, version)   // the record's size before the version
_Static_assert(MANIFEST_V0 == 64, "the manifest's fields before the version keep their places");

typedef struct {
    bool used;
    manifest_t m;
    fig_app_t app;
    fig_screen_t scr;
    struct art *art;                       // its icon's artwork (FIG_ICON), or NULL: the manifest's glyph
    uint8_t *code;                         // the module's bytes (PSRAM; WAMR keeps pointers into them)
    wasm_module_t mod;
    wasm_module_inst_t inst;
    wasm_exec_env_t env;
    wasm_function_inst_t fn[NX];
    bool trapped;
    char why[96];                          // the trap, as the notification says it
    bool badFace;                          // its face_draw() trapped: not called again (until an update or a restart)
    bool badTile;                          // its tile_draw() or tile_tap() trapped: the same
    fig_tile_t tile;
    char tileEdge[32];                     // the tile's button, as the last tile_draw() gave it ("": none)
    int tileIcon;
    double retryAt;                        // its face or tile found no memory: the next try
    double drewAt;                         // when its face was last drawn (0: never)
    uint8_t room;                          // its face found no memory: 1 make_room asked of the frame loop, 2 made (one more try)
    double goneAt;                         // when its screen left the stack (unload after IDLE_UNLOAD_S)
    char edge[32];
    int edgeIcon;
    bool opened;                           // its screen was entered since it loaded: there is a place to keep
    uint8_t *snap;                         // its memory while suspended, zero runs packed (PSRAM), or NULL
    uint32_t snapLen;                      // the memory's bytes then (unpacked)
    double snapAt;                         // when: the longest suspended is forgotten first
    bool damaged;                          // the stored module failed its check: listed, never run
    bool noMem;                            // its last load found no memory: the next open tries again
    bool closeReq;                         // it called fig_close()
    char bar[16];                          // its top bar's button ("" none), and TimeText beside it
    int barIcon;
    bool barTime;
    int ongoing;                           // its ongoing activity + 1 (0: none)
    double noted, rang;                    // its last notification and alarm (a few seconds apart at least)
    struct { float v, lo, hi; double count_to; char text[12]; int icon; bool set; } comp;   // what its face() gave
    fig_comp_provider_t prov;
    const fig_comp_provider_t *provs[2];
    char provId[FIG_WASM_ID_MAX + 8];
    fig_list_t *list;                      // its list (fig_list; PSRAM), or NULL
    int imu;                               // its hold of the motion sensor + 1 (0: none), only while its screen shows
    bool loadReq;                          // load it when its screen has gone (an update of an app with background work)
    uint32_t nCall[NX], usMax[NX];         // each callback's time, for `app stats ID` (measured on the board)
    uint64_t usSum[NX];
} slot_t;

static slot_t *S;                          // [FIG_WASM_MAX], PSRAM
static bool rtUp;
static slot_t *cur;                        // the slot whose callback runs now
static const fig_xf_t *curF;               // inside draw: its transform and alpha
static float curA;
static bool tiling;                        // inside tile_draw() or tile_tap(): no sensors (nothing would stop them), no permission dialog
static int64_t deadline;                   // esp_timer us: the callback's time

// ----- the runtime: its memory in PSRAM -----
static void *w_malloc(unsigned n) { return heap_caps_malloc(n ? n : 1, MALLOC_CAP_SPIRAM); }
static void *w_realloc(void *p, unsigned n) { return heap_caps_realloc(p, n ? n : 1, MALLOC_CAP_SPIRAM); }
static void w_free(void *p) { heap_caps_free(p); }

/// A host call past the callback's time: a trap (the app's call ends when this returns).
static bool late(wasm_exec_env_t e)
{
    if (esp_timer_get_time() <= deadline) return false;
    wasm_runtime_set_exception(wasm_runtime_get_module_inst(e), "figos: the callback ran past its time");
    return true;
}
/// The calling app's slot, or NULL past the callback's time. Every import that does work asks for it, so a callback
/// looping on host calls ends at its time.
static slot_t *slot_of(wasm_exec_env_t e) { return e && !late(e) ? wasm_runtime_get_user_data(e) : NULL; }

// ----- imports: drawing -----
static const fig_theme_t *theme_of(slot_t *s) { (void)s; return fig_theme(); }
fig_color_t fig__panel_true(uint32_t rgb);          // core/theme.c
static fig_color_t role(int c)
{
    const fig_theme_t *t = theme_of(cur);
    if (c >> 24 == 1) {                            // FIG_RGB, as the panel shows it (kept: the search is some 100 steps)
        static struct { int c; fig_color_t v; } kept[32];
        static int at;
        for (int i = 0; i < 32; i++) if (kept[i].c == c) return kept[i].v;
        at = (at + 1) % 32;
        kept[at].c = c; kept[at].v = fig__panel_true((uint32_t)c & 0xFFFFFF);
        return kept[at].v;
    }
    switch (c) {
    case 0: return t->primary;               case 1: return t->onPrimary;
    case 2: return t->primaryContainer;      case 3: return t->onPrimaryContainer;
    case 4: return t->primaryDim;            case 5: return t->tertiary;
    case 6: return t->onTertiary;            case 7: return t->surfaceContainerLow;
    case 8: return t->surfaceContainer;      case 9: return t->surfaceContainerHigh;
    case 10: return t->onSurface;            case 11: return t->onSurfaceVariant;
    case 12: return t->outline;              case 13: return t->outlineVariant;
    case 14: return t->error;                case 15: return t->onError;
    case 16: return t->errorContainer;       case 17: return t->onErrorContainer;
    case 18: return t->track;                case 19: return t->success;
    case 20: return t->warning;              case 21: return t->info;
    case 23: return t->seed;                 case 24: return t->successContainer;
    default: return (fig_color_t){ 0, 0, 0 };
    }
}
static const fig_text_style_t *type_role(int t)
{
    static const fig_text_style_t *const T[] = {
        &FIG_TYPE_DISPLAY_LARGE, &FIG_TYPE_DISPLAY_MEDIUM, &FIG_TYPE_DISPLAY_SMALL, &FIG_TYPE_TITLE_LARGE, &FIG_TYPE_TITLE_MEDIUM,
        &FIG_TYPE_TITLE_SMALL, &FIG_TYPE_LABEL_LARGE, &FIG_TYPE_LABEL_MEDIUM, &FIG_TYPE_LABEL_SMALL, &FIG_TYPE_BODY_LARGE,
        &FIG_TYPE_BODY_MEDIUM, &FIG_TYPE_BODY_SMALL, &FIG_TYPE_NUMERAL_EXTRA_LARGE, &FIG_TYPE_NUMERAL_LARGE,
        &FIG_TYPE_NUMERAL_MEDIUM, &FIG_TYPE_NUMERAL_SMALL, &FIG_TYPE_NUMERAL_EXTRA_SMALL,
    };
    return t >= 0 && t < (int)(sizeof T / sizeof T[0]) ? T[t] : &FIG_TYPE_BODY_MEDIUM;
}
// the SDK's icons (figos_app.h FIG_I_*), a stable subset of the OS's, and their manifest names
static const struct { const char *name; int icon; } ICONS[] = {
    { "none", FIG_ICON_NONE }, { "check", FIG_ICON_CHECK }, { "close", FIG_ICON_CLOSE }, { "add", FIG_ICON_ADD },
    { "remove", FIG_ICON_REMOVE }, { "play", FIG_ICON_PLAY }, { "pause", FIG_ICON_PAUSE }, { "stop", FIG_ICON_STOP },
    { "refresh", FIG_ICON_REFRESH }, { "settings", FIG_ICON_SETTINGS }, { "info", FIG_ICON_INFO }, { "timer", FIG_ICON_TIMER },
    { "list", FIG_ICON_LIST }, { "edit", FIG_ICON_EDIT }, { "trophy", FIG_ICON_TROPHY }, { "target", FIG_ICON_TARGET },
    { "grid", FIG_ICON_GRID }, { "bolt", FIG_ICON_BOLT }, { "coffee", FIG_ICON_COFFEE }, { "music_note", FIG_ICON_MUSIC_NOTE },
    { "lightbulb", FIG_ICON_LIGHTBULB }, { "undo", FIG_ICON_UNDO }, { "sunny", FIG_ICON_SUNNY }, { "lock", FIG_ICON_LOCK },
    { "timelapse", FIG_ICON_TIMELAPSE }, { "restart", FIG_ICON_RESTART }, { "center", FIG_ICON_CENTER_FOCUS },
};
#define NICONS ((int)(sizeof ICONS / sizeof ICONS[0]))
static int icon_of(int i) { return i >= 0 && i < NICONS ? ICONS[i].icon : FIG_ICON_NONE; }

static bool drawing(wasm_exec_env_t e) { return curF && !late(e); }
static bool num_ok(float v) { return v == v && v > -1e5f && v < 1e5f; }   // (NaN and far-off coordinates: nothing drawn)
static void h_fill_rrect(wasm_exec_env_t e, float x, float y, float w, float h, float r, int c, float a)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y) || !num_ok(w) || !num_ok(h) || !num_ok(r)) return;
    fig_rrect(curF, x, y, w, h, r, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
}
static void h_fill_circle(wasm_exec_env_t e, float x, float y, float r, int c, float a)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y) || !num_ok(r)) return;
    fig_circle(curF, x, y, r, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
}
static void h_arc(wasm_exec_env_t e, float x, float y, float r, float w, float d0, float d1, int c, float a)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y) || !num_ok(r) || !num_ok(w) || !num_ok(d0) || !num_ok(d1)) return;
    const float k = curF->k, rad = 3.14159265f / 180;
    fig_gfx_arc(FIG_X(curF, x), FIG_Y(curF, y), r * k, w * k, d0 * rad, d1 * rad, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
}
static void h_line(wasm_exec_env_t e, float x0, float y0, float x1, float y1, float w, int c, float a)
{
    if (!drawing(e) || !num_ok(x0) || !num_ok(y0) || !num_ok(x1) || !num_ok(y1) || !num_ok(w)) return;
    fig_gfx_line(FIG_X(curF, x0), FIG_Y(curF, y0), FIG_X(curF, x1), FIG_Y(curF, y1), w * curF->k, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
}
static void cstr(char *out, int cap, const char *s, int n) { if (n < 0) n = 0; if (n > cap - 1) n = cap - 1; memcpy(out, s, (size_t)n); out[n] = 0; }
static float h_text(wasm_exec_env_t e, int t, const char *s, int n, float x, float y, int align, int c, float a)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y)) return 0;
    char b[128];
    cstr(b, sizeof b, s, n);
    const fig_text_style_t *st = type_role(t);
    fig_color_t col = role(c);
    float al = curA * (a < 0 ? 0 : a > 1 ? 1 : a);
    if (align == 3) { fig_text_mid(st, b, curF, x, y, col, al); return fig_text_width(st, b); }
    if (align == 1) return fig_text_c(st, b, curF, x, y, col, al);
    if (align == 2) { float w = fig_text_width(st, b); fig_text(st, b, curF, x - w, y, col, al); return w; }
    return fig_text(st, b, curF, x, y, col, al);
}
static void h_text_arc(wasm_exec_env_t e, int t, const char *s, int n, float r, float deg, int c, float a)
{
    if (!drawing(e) || !num_ok(r) || !num_ok(deg) || r < 1 || r > FIG_REF_W) return;
    char b[32];
    cstr(b, sizeof b, s, n);
    fig_text_arc(type_role(t), b, curF, FIG_REF_C, FIG_REF_C, r, deg, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
}
/// A complication's slot on the app's watch face (fig_face_slot).
static int h_face_slot(wasm_exec_env_t e, int i, float x, float y, float d, const char *def, int n, int accent, int disc, int ring)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y) || !num_ok(d) || d > FIG_REF_W) return 0;
    char b[32];
    cstr(b, sizeof b, def, n);
    return fig_face_slot(curF, curA, i, x, y, d, b, role(accent), role(disc), role(ring));
}
static void h_face_ring(wasm_exec_env_t e, float r, float x, float y, float w, float h) { if (drawing(e)) fig_face_ring(r, x, y, w, h); }
/// The palettes of the app's watch face (fig_face_palette).
static int h_face_palette(wasm_exec_env_t e, const int32_t *c, int bytes)
{
    if (!drawing(e)) return 0;
    fig_color_t v[8];
    int n = bytes / 4 > 8 ? 8 : bytes / 4;
    for (int i = 0; i < n; i++) v[i] = role(c[i]);
    return fig_face_palette(v, n);
}
static void h_wedge(wasm_exec_env_t e, float x, float y, float r, float d0, float d1, int c, float a)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y) || !num_ok(r) || !num_ok(d0) || !num_ok(d1) || d1 <= d0 || r <= 0) return;
    a = curA * (a < 0 ? 0 : a > 1 ? 1 : a);
    if (d1 - d0 >= 359.9f) { fig_circle(curF, x, y, r, role(c), a); return; }
    float xy[2 * 124];
    int n = 0, steps = 2 + (int)((d1 - d0) / 3);
    xy[n++] = FIG_X(curF, x); xy[n++] = FIG_Y(curF, y);
    for (int i = 0; i <= steps; i++) {
        float t = (d0 + (d1 - d0) * i / steps) * (3.14159265f / 180);
        xy[n++] = FIG_X(curF, x + r * cosf(t)); xy[n++] = FIG_Y(curF, y + r * sinf(t));
    }
    fig_gfx_fill_poly(xy, n / 2, role(c), a);
}
/// A text wrapped in a box (in draw(): drawn; anywhere: measured). Its height.
static float h_text_box(wasm_exec_env_t e, int t, const char *s, int n, float x, float y, float w, int lines, int align, int c, float a)
{
    if (late(e) || !num_ok(x) || !num_ok(y) || !(w >= 1 && w <= FIG_REF_W) || lines < 1 || align < 0 || align > 2) return 0;
    char b[256];
    cstr(b, sizeof b, s, n);
    if (!curF) {                                   // measured: only wrapped (a layer is the text drawn, several ms each)
        fig_text_line_t line[8];
        const fig_text_box_t box = { 0, w, NULL, NULL, lines > 8 ? 8 : lines };
        return fig_text_wrap(type_role(t), b, 0, &box, line, 8) * type_role(t)->line;
    }
    const fig_text_layer_t *l = fig_text_layer(type_role(t), b, w, lines > 8 ? 8 : lines,
                                               align == 1 ? FIG_TEXT_CENTER : align == 2 ? FIG_TEXT_RIGHT : FIG_TEXT_LEFT);
    if (!l) return 0;
    fig_layer(l, curF, x, y, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
    return l->box_h;
}
static float h_text_width(wasm_exec_env_t e, int t, const char *s, int n) { if (late(e)) return 0; char b[128]; cstr(b, sizeof b, s, n); return fig_text_width(type_role(t), b); }
static void h_icon(wasm_exec_env_t e, int i, float x, float y, float sz, int c, float a)
{
    if (!drawing(e) || !num_ok(x) || !num_ok(y) || !num_ok(sz) || sz < 0 || sz > 466) return;
    fig_icon(curF, icon_of(i), x, y, sz, role(c), curA * (a < 0 ? 0 : a > 1 ? 1 : a));
}
static void h_edge_button(wasm_exec_env_t e, const char *s, int n, int icon)
{
    slot_t *sl = slot_of(e);
    if (!sl) return;
    cstr(tiling ? sl->tileEdge : sl->edge, sizeof sl->edge, s, n);
    *(tiling ? &sl->tileIcon : &sl->edgeIcon) = icon > 0 ? icon_of(icon) : -1;
}
// ----- imports: the screen, time -----
static int h_display_size(wasm_exec_env_t e) { return FIG_W; }
static double h_now(wasm_exec_env_t e) { late(e); return fig_now(); }
static int h_clock(wasm_exec_env_t e)
{
    if (late(e)) return -1;
    time_t t = time(NULL);
    if (t < 1700000000) return -1;                   // not set yet
    struct tm tm;
    localtime_r(&t, &tm);
    return tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
}
/// The same in milliseconds, for a hand that sweeps. The clock counts whole seconds: where one starts is learnt from
/// fig_now() as they pass (right from the first that does).
static int h_clock_ms(wasm_exec_env_t e)
{
    const int s = h_clock(e);
    if (s < 0) return -1;
    static double start = 1e9;                        // fig_now() where second 0 would have started
    const double x = fig_now() - s;
    if (x < start || x > start + 1.05) start = x;   // (set, or past midnight: from here)
    else if (x > start + 0.999) start = x - 0.999;
    return s * 1000 + (int)((x - start) * 1000);
}
static void h_wake_at(wasm_exec_env_t e, double t) { slot_t *s = slot_of(e); if (s) fig_wake_at(&s->app, t != t ? -1 : t); }
static void h_keep_on(wasm_exec_env_t e, int on) { slot_t *s = slot_of(e); if (s) fig_screen_keep_on(&s->app, on != 0); }
static void h_close(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) s->closeReq = true; }
static void h_log(wasm_exec_env_t e, const char *s, int n)
{
    slot_t *sl = slot_of(e);
    if (!sl) return;
    char b[120];
    cstr(b, sizeof b, s, n);
    for (char *p = b; *p; p++) if ((unsigned char)*p < ' ') *p = ' ';
    ESP_LOGI(TAG, "%s: %s", sl ? sl->m.id : "?", b);
}
// ----- imports: the lights round the edge (fig_hw.h; nothing on a board without them) -----
static int h_leds_count(wasm_exec_env_t e) { return fig_leds_count(); }
static float h_leds_angle(wasm_exec_env_t e, int i) { return fig_leds_angle(i); }
static void h_leds_begin(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) fig_leds_begin(&s->app); }
static void h_leds_point(wasm_exec_env_t e, float a, int rgb, float level)
{
    slot_t *s = slot_of(e);
    if (s && a == a && level == level) fig_leds_point(&s->app, a, (uint32_t)rgb & 0xFFFFFF, level);
}
static void h_leds_arc(wasm_exec_env_t e, float a, float h, int rgb, float level)
{
    slot_t *s = slot_of(e);
    if (s && a == a && h == h && level == level) fig_leds_arc(&s->app, a, h, (uint32_t)rgb & 0xFFFFFF, level);
}
static void h_leds_release(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) fig_leds_set(&s->app, NULL, 0); }
// ----- imports: the watch's sensors, records and phone (fig_health.h, fig_gps.h, fig_phone.h): FIG_ERR_UNSUPPORTED
// without them; heart rate, the records and the GPS ask the user the first time (as natively) -----
static int h_hr_start(wasm_exec_env_t e) { slot_t *s = slot_of(e); return !s ? FIG_ERR_ARG : tiling ? FIG_ERR_DENIED : fig_hr_start(&s->app); }
static void h_hr_stop(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) fig_hr_stop(&s->app); }
static int h_hr_bpm(wasm_exec_env_t e)
{
    slot_t *s = slot_of(e);
    fig_hr_t h;
    return s && fig_hr_get(&s->app, &h) ? h.bpm : -1;
}
static int h_gps_start(wasm_exec_env_t e) { slot_t *s = slot_of(e); return !s ? FIG_ERR_ARG : tiling ? FIG_ERR_DENIED : fig_gps_start(&s->app); }
static void h_gps_stop(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) fig_gps_stop(&s->app); }
static int h_gps_get(wasm_exec_env_t e, double *out, int cap)
{
    slot_t *s = slot_of(e);
    fig_gps_t g;
    if (!s || cap < 4 * (int)sizeof(double)) return FIG_ERR_ARG;
    if (!fig_gps_get(&s->app, &g)) return -1;
    double v[4] = { g.lat, g.lon, g.alt_m, g.sats };
    memcpy(out, v, sizeof v);
    return g.fix ? 1 : 0;
}
// the records as ints (figos_app.h FIG_HEALTH_*): kcal, goal, hr min, max, then 24 each of hr lo, hi, SpO2 lo, hi,
// stress lo, hi; the sleep: valid, start, end, n, then n × (kind, seconds)
static bool tile_asks(slot_t *s) { return tiling && fig_permission(&s->app, FIG_PERM_HEALTH) == FIG_PERM_ASK; }   // (the app asks, opened)
static int h_health_today(wasm_exec_env_t e, int32_t *out, int cap)
{
    slot_t *s = slot_of(e);
    fig_health_day_t d;
    const int base = (4 + 6 * FIG_HEALTH_HOURS) * 4;
    if (!s || cap < base) return FIG_ERR_ARG;
    int r = tile_asks(s) ? FIG_ERR_DENIED : fig_health_today(&s->app, &d);
    if (r != FIG_OK) return r;
    int32_t *o = out;
    *o++ = d.kcal; *o++ = d.kcal_goal; *o++ = d.hr_min; *o++ = d.hr_max;
    const uint8_t *rows[6] = { d.hr_lo, d.hr_hi, d.spo2_lo, d.spo2_hi, d.stress_lo, d.stress_hi };
    for (int k = 0; k < 6; k++) for (int h = 0; h < FIG_HEALTH_HOURS; h++) *o++ = rows[k][h];
    // Keep ABI 1 apps built with the original buffer size working; newer apps ask for figos_app.h's FIG_HEALTH_INTS.
    if (cap >= base + (7 + 4 * FIG_HEALTH_HOURS) * 4) {
        o[0] = d.steps; o[1] = d.steps_goal; o[2] = d.dist_m;
        o[3] = d.active_min; o[4] = d.active_goal; o[5] = d.stand; o[6] = d.stand_goal;
        o += 7;
        const uint16_t *steps[2] = { d.steps_h, d.kcal_h };
        for (int k = 0; k < 2; k++) for (int h = 0; h < FIG_HEALTH_HOURS; h++) *o++ = steps[k][h];
        for (int h = 0; h < FIG_HEALTH_HOURS; h++) *o++ = d.active_h[h];
        for (int h = 0; h < FIG_HEALTH_HOURS; h++) *o++ = d.stand_h[h];
    }
    return FIG_OK;
}
static int h_health_sleep(wasm_exec_env_t e, int32_t *out, int cap)
{
    slot_t *s = slot_of(e);
    fig_sleep_t sl;
    if (!s || cap < (4 + 2 * FIG_SLEEP_STAGES) * 4) return FIG_ERR_ARG;
    int r = tile_asks(s) ? FIG_ERR_DENIED : fig_health_sleep(&s->app, &sl);
    if (r != FIG_OK) return r;
    out[0] = sl.valid; out[1] = (int32_t)sl.start; out[2] = (int32_t)sl.end; out[3] = sl.n;   // ponytail: UTC in 32 bits, till 2038
    for (int i = 0; i < sl.n && i < FIG_SLEEP_STAGES; i++) { out[4 + 2 * i] = sl.stage[i].kind; out[5 + 2 * i] = (int32_t)sl.stage[i].seconds; }
    return FIG_OK;
}
static int h_phone_linked(wasm_exec_env_t e) { return !late(e) && fig_phone_linked(); }
// -1: no media; else bit 0 available, bit 1 playing
// The phone's services (FMC Companion's mini-app RPC, protocol R1): a message out, the replies back in a queue for the one
// app that asked last. The OS says who asks before each request (R1I, its id), so an app can't ask as another.
#define RPC_MAX 128                        // a message, at most (the phone link's)
#define RPC_QUEUE 32                       // replies waiting (a request's: 20 records at most)
static struct rpc { slot_t *to; int head, n; uint8_t len[RPC_QUEUE], msg[RPC_QUEUE][RPC_MAX]; } *rpc;   // PSRAM
static int h_phone_send(wasm_exec_env_t e, const uint8_t *m, int n)
{
    slot_t *s = slot_of(e);
    if (!s || n < 5 || n > RPC_MAX || memcmp(m, "R1Q", 3)) return FIG_ERR_ARG;
    if (fig_app_foreground() != &s->app) return FIG_ERR_DENIED;   // (the phone is asked for what the user looks at)
    if (!rpc && !(rpc = heap_caps_calloc(1, sizeof *rpc, MALLOC_CAP_SPIRAM))) return FIG_ERR_NO_MEM;
    if (rpc->to != s) { rpc->to = s; rpc->n = 0; }
    char who[3 + FIG_WASM_ID_MAX + 1];
    int r = board_phone_rpc(who, snprintf(who, sizeof who, "R1I%s", s->m.id));
    return r == FIG_OK ? board_phone_rpc(m, n) : r;
}
static int h_phone_recv(wasm_exec_env_t e, uint8_t *out, int cap)
{
    slot_t *s = slot_of(e);
    if (!s || !rpc || rpc->to != s || !rpc->n) return 0;
    int k = rpc->head, n = rpc->len[k];
    if (n > cap) return FIG_ERR_TOO_BIG;
    memcpy(out, rpc->msg[k], (size_t)n);
    rpc->head = (k + 1) % RPC_QUEUE; rpc->n--;
    return n;
}
void fig__wasm_phone(const void *m, int n)
{
    if (!rpc || !rpc->to || n < 4 || n > RPC_MAX) return;
    if (!memcmp(m, "R1C", 3)) {                    // "R1C" id: that app's settings changed on the phone; it gets "R1C"
        const char *id = rpc->to->m.id;
        if ((size_t)(n - 3) != strlen(id) || memcmp((const char *)m + 3, id, (size_t)(n - 3))) return;
        n = 3;
    } else if (n < 5 || memcmp(m, "R1A", 3)) return;
    if (rpc->n == RPC_QUEUE) return;               // (full: the app asks again for what's missing)
    int k = (rpc->head + rpc->n++) % RPC_QUEUE;
    memcpy(rpc->msg[k], m, (size_t)n); rpc->len[k] = (uint8_t)n;
}
static int h_media_state(wasm_exec_env_t e)
{
    fig_media_t m;
    if (late(e) || !fig_media_get(&m)) return -1;
    return m.available | m.playing << 1;
}
// which 0: the title, 1: the artist; its length (cut to cap), -1 none
static int h_media_text(wasm_exec_env_t e, int which, char *out, int cap)
{
    fig_media_t m;
    if (late(e) || cap < 0 || !fig_media_get(&m)) return -1;
    const char *t = which ? m.artist : m.title;
    int n = (int)strlen(t);
    memcpy(out, t, (size_t)(n < cap ? n : cap));
    return n;
}
static int h_media_cmd(wasm_exec_env_t e, int cmd) { return late(e) ? FIG_ERR_ARG : fig_media_cmd((fig_media_cmd_t)cmd); }
// as ints (figos_app.h FIG_WEATHER_*): temp, code, first hour, sunrise, sunset, received, 24 × (temp, code), 7 × (lo, hi, code)
static int h_weather_get(wasm_exec_env_t e, int32_t *out, int cap)
{
    fig_weather_t w;
    if (late(e) || cap < (6 + 2 * FIG_WEATHER_HOURS + 3 * FIG_WEATHER_DAYS) * 4) return FIG_ERR_ARG;
    if (!fig_weather_get(&w)) return FIG_ERR_NOT_FOUND;
    int32_t *o = out;
    *o++ = w.temp_c; *o++ = w.code; *o++ = w.first_hour;
    *o++ = (int32_t)w.sunrise; *o++ = (int32_t)w.sunset; *o++ = (int32_t)w.received;
    for (int i = 0; i < FIG_WEATHER_HOURS; i++) { *o++ = w.hour[i].temp_c; *o++ = w.hour[i].code; }
    for (int d = 0; d < FIG_WEATHER_DAYS; d++) { *o++ = w.day[d].lo_c; *o++ = w.day[d].hi_c; *o++ = w.day[d].code; }
    return FIG_OK;
}
static int h_weather_city(wasm_exec_env_t e, char *out, int cap)
{
    fig_weather_t w;
    if (late(e) || cap < 0 || !fig_weather_get(&w)) return -1;
    int n = (int)strlen(w.city);
    memcpy(out, w.city, (size_t)(n < cap ? n : cap));
    return n;
}
// ----- imports: gestures, sounds, the tilt (figOS of 2026-12-22 on; an older one refuses a module that asks) -----
static void h_swipe_content(wasm_exec_env_t e, int on) { slot_t *s = slot_of(e); if (s) s->scr.swipe = on ? FIG_SWIPE_CONTENT : FIG_SWIPE_BACK; }
static void h_sfx(wasm_exec_env_t e, int kind)
{
    static const uint8_t K[] = { FIG_SFX_CLICK, FIG_SFX_SUCCESS, FIG_SFX_FAILURE, FIG_SFX_START };
    slot_t *s = slot_of(e);
    if (s && kind >= 0 && kind < (int)sizeof K && fig_app_foreground() == &s->app) fig_sfx(K[kind]);
}
static void h_alarm(wasm_exec_env_t e, float gain)            // from the background too: an app with a frame() of its own
{
    slot_t *s = slot_of(e);
    if (!s || !s->fn[X_FRAME] || !(gain > 0) || fig_now() - s->rang < 4) return;
    s->rang = fig_now();
    fig_sfx_gain(FIG_SFX_ALARM, gain > 2.5f ? 2.5f : gain);
}
static void h_notify(wasm_exec_env_t e, const char *t, int tn, const char *b, int bn)
{
    slot_t *s = slot_of(e);
    if (!s || fig_now() - s->noted < 4) return;
    s->noted = fig_now();
    char title[48], text[120];
    cstr(title, sizeof title, t, tn); cstr(text, sizeof text, b, bn);
    fig_notify(&s->app, title, text, NULL, NULL);
}
static void h_confirm(wasm_exec_env_t e, int ok, const char *t, int n)
{
    slot_t *s = slot_of(e);
    char b[48];
    cstr(b, sizeof b, t, n);
    if (s && fig_app_foreground() == &s->app) fig_confirm_show(ok != 0, b, &s->app);
}
static int h_clock_24h(wasm_exec_env_t e) { return fig__clock_24h(); }
// The app's list (fig_list.h): the OS lays it out, scrolls, shrinks and hit-tests it; list_row() draws a row's content
static void list_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed);
static void h_list(wasm_exec_env_t e, const int32_t *rows, int bytes, int top)
{
    slot_t *s = slot_of(e);
    if (!s || curF) return;                           // (not while it's drawn)
    int n = bytes / 4;
    if (n <= 0) { heap_caps_free(s->list); s->list = NULL; return; }
    if (!s->list && !(s->list = fig_list_alloc())) return;
    fig_list_t *L = s->list;
    float at = L->n && top < 0 ? fig_list_first_offset(L) : 0;
    const scaling_list_t was = L->sl;
    L->n = n > FIG_LIST_MAX ? FIG_LIST_MAX : n; L->ctx = s; L->draw = list_row;
    for (int i = 0; i < L->n; i++) {
        int h = rows[i], head = h < 0;                // < 0: a header, no shape of its own
        if (head) h = h < -FIG_REF_H ? FIG_REF_H : -h;
        L->h[i] = (int16_t)(h < 1 ? 1 : h > FIG_REF_H ? FIG_REF_H : h);
        L->w[i] = head ? FIG_LIST_HEADER_W : FIG_ROW_W;
        L->r0[i] = head ? 0 : (int16_t)FIG_RADIUS_M;
    }
    // (a last card ends higher: at 414 wide its corners of 36 are inside the glass down to y 366)
    fig_list_reset(L, FIG_LIST_PAD_TOP, L->r0[L->n - 1] ? FIG_REF_H - 366 : FIG_LIST_PAD_BOTTOM, false);
    if (top > 0 && top < L->n) {                      // that row where the first one rests
        L->sl.anchor = top; L->sl.anchor_up = false; L->sl.anchor_edge = L->sl.pad_top;
        sl_scroll_by(&L->sl, 0);
    } else if (at != 0 && was.anchor < L->n) {        // new rows under a scrolled list: it stays where it was
        L->sl.anchor = was.anchor; L->sl.anchor_up = was.anchor_up; L->sl.anchor_edge = was.anchor_edge;
        sl_scroll_by(&L->sl, 0);
    }
}
static int h_battery(wasm_exec_env_t e)
{
    bool usb = false, charging = false;
    int b = board_caps() & BOARD_CAP_BATTERY ? board_battery(&usb, &charging) : -1;
    return b < 0 ? -1 : (b > 100 ? 100 : b) | (charging ? 256 : 0);
}
static int h_date(wasm_exec_env_t e)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    return tm.tm_year + 1900 < 2025 ? 0 : (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}
static void ongoing_off(slot_t *s) { if (s->ongoing) fig_ongoing_end(s->ongoing - 1); s->ongoing = 0; }
static void h_ongoing(wasm_exec_env_t e, float p, double count_to, int icon, const char *t, int n)
{
    slot_t *s = slot_of(e);
    char b[48];
    cstr(b, sizeof b, t, n);
    if (!s) return;
    ongoing_off(s);
    if (p >= 0 && s->fn[X_FRAME])
        s->ongoing = fig_ongoing_start(&s->app, &(fig_ongoing_t){ .icon = icon_of(icon), .progress = p > 1 ? 1 : p, .status = b, .count_to = count_to, .timeout_s = 65000 }) + 1;
}
static void h_ongoing_progress(wasm_exec_env_t e, float p) { slot_t *s = slot_of(e); if (s && s->ongoing && p >= 0) fig_ongoing_update(s->ongoing - 1, p > 1 ? 1 : p, NULL); }
static void h_face_value(wasm_exec_env_t e, float v, float lo, float hi, double count_to, int icon, const char *t, int n)
{
    slot_t *s = slot_of(e);
    if (!s || !num_ok(v) || !num_ok(lo) || !num_ok(hi)) return;
    s->comp.v = v; s->comp.lo = lo; s->comp.hi = hi; s->comp.count_to = count_to; s->comp.icon = icon_of(icon); s->comp.set = true;
    cstr(s->comp.text, sizeof s->comp.text, t, n);
}
static void h_face_changed(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) fig_comp_changed(s->provId); }
static void h_top_bar(wasm_exec_env_t e, const char *t, int n, int icon, int time)
{
    slot_t *s = slot_of(e);
    if (!s) return;
    cstr(s->bar, sizeof s->bar, t, n);
    s->barIcon = icon > 0 ? icon_of(icon) : -1; s->barTime = time != 0; s->scr.time = time != 0;
}
#define MENUS 8                                      // its menus: 0 the button's own, 1… submenus
#define MROWS 32
static struct { char label[28], sub[28]; int icon; } (*mrow)[MROWS], *mcur;   // [MENUS], PSRAM
static void h_menu_row(wasm_exec_env_t e, const char *l, int ln, const char *t, int tn, int icon)
{
    if (late(e) || !mcur) return;
    cstr(mcur->label, sizeof mcur->label, l, ln); cstr(mcur->sub, sizeof mcur->sub, t, tn);
    mcur->icon = icon > 0 ? icon_of(icon) : -1;
}
static int h_imu_start(wasm_exec_env_t e, int hz)
{
    slot_t *s = slot_of(e);
    if (!s) return FIG_ERR_ARG;
    if (tiling) return FIG_ERR_DENIED;
    if (!s->imu) s->imu = fig_imu_start(&s->app, hz < 1 ? 1 : hz > 60 ? 60 : hz, 4) + 1;   // (a handle + 1; -1: no sensor)
    return s->imu ? FIG_OK : FIG_ERR_UNSUPPORTED;
}
static slot_t *micOf;                                // whose recording the samples are (the last to start one)
static void imu_off(slot_t *s) { if (s->imu) { fig_imu_stop(s->imu - 1); s->imu = 0; } }
static void h_imu_stop(wasm_exec_env_t e) { slot_t *s = slot_of(e); if (s) imu_off(s); }
static int h_imu_get(wasm_exec_env_t e, float *out, int cap)
{
    slot_t *s = slot_of(e);
    fig_imu_t m;
    if (!s || !s->imu || cap < 3 * (int)sizeof *out || !fig_imu_get(s->imu - 1, &m)) return 0;
    float v[3] = { m.ax, m.ay, m.az };
    memcpy(out, v, sizeof v);
    return 1;
}
static void h_vibrate(wasm_exec_env_t e, int ms, float strength) { if (!late(e) && strength == strength) fig_vibrate(ms, strength); }
// ----- imports: the microphone, through the permission service (fig_perm.h) -----
static int h_mic_start(wasm_exec_env_t e)
{
    slot_t *s = slot_of(e);
    if (!s) return FIG_ERR_ARG;
    if (!fig_has(FIG_HW_MIC)) return FIG_ERR_UNSUPPORTED;
    fig_perm_t p = fig_permission(&s->app, FIG_PERM_MIC);
    if (p == FIG_PERM_ASK) fig_permission_request(&s->app, FIG_PERM_MIC, NULL, NULL);
    if (p != FIG_PERM_ALLOWED) return FIG_ERR_DENIED;
    if (!fig_mic_start(&s->app)) return FIG_ERR_BUSY;
    micOf = s;
    return FIG_OK;
}
// 1: speech in it, 0: none, FIG_ERR_NOT_FOUND: it wasn't recording (never started, or the system stopped it)
static int h_mic_stop(wasm_exec_env_t e)
{
    slot_t *s = slot_of(e);
    size_t n;
    if (!s || micOf != s) return FIG_ERR_NOT_FOUND;
    if (!fig_mic_stop(&s->app, &n)) { micOf = NULL; return FIG_ERR_NOT_FOUND; }
    return fig_mic_speech();
}
// (the board says -1 till its first samples: 0 to the app, whose -1 means that it doesn't record)
static float h_mic_level(wasm_exec_env_t e) { slot_t *s = slot_of(e); return s && micOf == s && fig_mic_live() ? fmaxf(fig_mic_level(), 0) : -1; }
static int h_mic_read(wasm_exec_env_t e, int at, int16_t *out, int cap)
{
    slot_t *s = slot_of(e);
    size_t n;
    if (!s || micOf != s || at < 0 || cap < 0) return FIG_ERR_ARG;
    const int16_t *pcm = audio_rec_peek(&n);
    if (!pcm || (size_t)at >= n) return 0;
    size_t k = n - (size_t)at;
    if (k > (size_t)cap / 2) k = (size_t)cap / 2;
    memcpy(out, pcm + at, k * 2);
    return (int)k;
}
// ----- imports: its data -----
static bool key_from(char k[FSTORE_KEY], const char *s, int n)
{
    if (n < 1 || n >= FSTORE_KEY) return false;
    memcpy(k, s, (size_t)n); k[n] = 0;
    if (memchr(k, 0, (size_t)n) || k[0] == 0x01) return false;
    return true;
}
static int h_store_get(wasm_exec_env_t e, const char *ks, int kn, uint8_t *buf, int cap)
{
    slot_t *s = slot_of(e);
    char k[FSTORE_KEY];
    if (!s || !key_from(k, ks, kn) || cap < 0) return FIG_ERR_ARG;
    int len = 0;
    fig_err_t r = fig_store_get(&s->app, k, buf, cap, &len);
    return r == FIG_OK ? len : r;
}
static int h_store_put(wasm_exec_env_t e, const char *ks, int kn, const uint8_t *v, int len)
{
    slot_t *s = slot_of(e);
    char k[FSTORE_KEY];
    if (!s || !key_from(k, ks, kn) || len < 0 || len > FIG_STORE_VALUE_MAX) return FIG_ERR_ARG;
    return fig_store_put(&s->app, k, v, len);
}
static int h_store_delete(wasm_exec_env_t e, const char *ks, int kn)
{
    slot_t *s = slot_of(e);
    char k[FSTORE_KEY];
    if (!s || !key_from(k, ks, kn)) return FIG_ERR_ARG;
    return fig_store_delete(&s->app, k);
}
static int h_setting_get(wasm_exec_env_t e, const char *ks, int kn, char *out, int cap)
{
    slot_t *s = slot_of(e);
    char k[32], v[128];
    if (!s || kn < 1 || kn > FIG_SETTINGS_KEY_MAX || cap < 0) return -1;
    cstr(k, sizeof k, ks, kn);
    if (!fig_settings_get(&s->app, k, v, sizeof v)) return -1;
    int n = (int)strlen(v);
    memcpy(out, v, (size_t)(n < cap ? n : cap));
    return n;
}
static int h_setting_set(wasm_exec_env_t e, const char *ks, int kn, const char *vs, int vn)
{
    slot_t *s = slot_of(e);
    char k[32], v[128];
    if (!s || kn < 1 || kn > FIG_SETTINGS_KEY_MAX || vn < 0 || vn >= (int)sizeof v) return 0;
    cstr(k, sizeof k, ks, kn);
    cstr(v, sizeof v, vs, vn);
    return fig_settings_set(&s->app, k, v) ? 1 : 0;
}

// "*~": a pointer and the length after it, the whole range checked against the app's memory before the call. (Copied
// to PSRAM when the runtime starts: WAMR keeps the table and may sort it, and statics are internal RAM.)
static const NativeSymbol NATIVES[] = {
    { "fill_rrect", (void *)h_fill_rrect, "(fffffif)", NULL },
    { "fill_circle", (void *)h_fill_circle, "(fffif)", NULL },
    { "arc", (void *)h_arc, "(ffffffif)", NULL },
    { "line", (void *)h_line, "(fffffif)", NULL },
    { "text", (void *)h_text, "(i*~ffiif)f", NULL },
    { "text_arc", (void *)h_text_arc, "(i*~ffif)", NULL },
    { "face_slot", (void *)h_face_slot, "(ifff*~iii)i", NULL },
    { "face_palette", (void *)h_face_palette, "(*~)i", NULL },
    { "face_ring", (void *)h_face_ring, "(fffff)", NULL },
    { "text_width", (void *)h_text_width, "(i*~)f", NULL },
    { "text_box", (void *)h_text_box, "(i*~fffiiif)f", NULL },
    { "list", (void *)h_list, "(*~i)", NULL },
    { "icon", (void *)h_icon, "(ifffif)", NULL },
    { "edge_button", (void *)h_edge_button, "(*~i)", NULL },
    { "display_size", (void *)h_display_size, "()i", NULL },
    { "now", (void *)h_now, "()F", NULL },
    { "clock", (void *)h_clock, "()i", NULL },
    { "clock_ms", (void *)h_clock_ms, "()i", NULL },
    { "wake_at", (void *)h_wake_at, "(F)", NULL },
    { "keep_on", (void *)h_keep_on, "(i)", NULL },
    { "close", (void *)h_close, "()", NULL },
    { "log", (void *)h_log, "(*~)", NULL },
    { "leds_count", (void *)h_leds_count, "()i", NULL },
    { "leds_angle", (void *)h_leds_angle, "(i)f", NULL },
    { "leds_begin", (void *)h_leds_begin, "()", NULL },
    { "leds_point", (void *)h_leds_point, "(fif)", NULL },
    { "leds_arc", (void *)h_leds_arc, "(ffif)", NULL },
    { "leds_release", (void *)h_leds_release, "()", NULL },
    { "store_get", (void *)h_store_get, "(*~*~)i", NULL },
    { "store_put", (void *)h_store_put, "(*~*~)i", NULL },
    { "store_delete", (void *)h_store_delete, "(*~)i", NULL },
    { "setting_get", (void *)h_setting_get, "(*~*~)i", NULL },
    { "setting_set", (void *)h_setting_set, "(*~*~)i", NULL },
    { "hr_start", (void *)h_hr_start, "()i", NULL },
    { "hr_stop", (void *)h_hr_stop, "()", NULL },
    { "hr_bpm", (void *)h_hr_bpm, "()i", NULL },
    { "gps_start", (void *)h_gps_start, "()i", NULL },
    { "gps_stop", (void *)h_gps_stop, "()", NULL },
    { "gps_get", (void *)h_gps_get, "(*~)i", NULL },
    { "health_today", (void *)h_health_today, "(*~)i", NULL },
    { "health_sleep", (void *)h_health_sleep, "(*~)i", NULL },
    { "phone_linked", (void *)h_phone_linked, "()i", NULL },
    { "phone_send", (void *)h_phone_send, "(*~)i", NULL },
    { "phone_recv", (void *)h_phone_recv, "(*~)i", NULL },
    { "media_state", (void *)h_media_state, "()i", NULL },
    { "media_text", (void *)h_media_text, "(i*~)i", NULL },
    { "media_cmd", (void *)h_media_cmd, "(i)i", NULL },
    { "weather_get", (void *)h_weather_get, "(*~)i", NULL },
    { "weather_city", (void *)h_weather_city, "(*~)i", NULL },
    { "vibrate", (void *)h_vibrate, "(if)", NULL },
    { "swipe_content", (void *)h_swipe_content, "(i)", NULL },
    { "sfx", (void *)h_sfx, "(i)", NULL },
    { "imu_start", (void *)h_imu_start, "(i)i", NULL },
    { "wedge", (void *)h_wedge, "(fffffif)", NULL },
    { "alarm", (void *)h_alarm, "(f)", NULL },
    { "notify", (void *)h_notify, "(*~*~)", NULL },
    { "confirm", (void *)h_confirm, "(i*~)", NULL },
    { "date", (void *)h_date, "()i", NULL },
    { "clock_24h", (void *)h_clock_24h, "()i", NULL },
    { "battery", (void *)h_battery, "()i", NULL },
    { "ongoing", (void *)h_ongoing, "(fFi*~)", NULL },
    { "ongoing_progress", (void *)h_ongoing_progress, "(f)", NULL },
    { "face_value", (void *)h_face_value, "(fffFi*~)", NULL },
    { "face_changed", (void *)h_face_changed, "()", NULL },
    { "top_bar", (void *)h_top_bar, "(*~ii)", NULL },
    { "menu_row", (void *)h_menu_row, "(*~*~i)", NULL },
    { "imu_stop", (void *)h_imu_stop, "()", NULL },
    { "mic_start", (void *)h_mic_start, "()i", NULL },
    { "mic_stop", (void *)h_mic_stop, "()i", NULL },
    { "mic_level", (void *)h_mic_level, "()f", NULL },
    { "mic_read", (void *)h_mic_read, "(i*~)i", NULL },
    { "imu_get", (void *)h_imu_get, "(*~)i", NULL },
};
#define NNATIVES ((int)(sizeof NATIVES / sizeof NATIVES[0]))

static bool runtime(void)
{
    if (rtUp) return true;
    RuntimeInitArgs a;
    memset(&a, 0, sizeof a);
    a.mem_alloc_type = Alloc_With_Allocator;
    a.mem_alloc_option.allocator.malloc_func = (void *)w_malloc;
    a.mem_alloc_option.allocator.realloc_func = (void *)w_realloc;
    a.mem_alloc_option.allocator.free_func = (void *)w_free;
    NativeSymbol *nat = heap_caps_malloc(sizeof NATIVES, MALLOC_CAP_SPIRAM);
    if (!nat) return false;                          // (no memory now: the next load tries again)
    memcpy(nat, NATIVES, sizeof NATIVES);
    a.native_module_name = "figos";
    a.native_symbols = nat;
    a.n_native_symbols = NNATIVES;
    rtUp = wasm_runtime_full_init(&a);
    if (rtUp) wasm_runtime_set_log_level(WASM_LOG_LEVEL_ERROR);   // (its warnings: a module's, said by this file instead)
    if (!rtUp) { heap_caps_free(nat); ESP_LOGW(TAG, "the WebAssembly runtime didn't start: installed apps can't run"); }
    return rtUp;
}

// ----- the manifest: the module's custom section "figos_app", read without running it -----
static bool leb(const uint8_t *b, uint32_t n, uint32_t *i, uint32_t *v)
{
    uint32_t r = 0;
    for (int s = 0; s < 35; s += 7) {
        if (*i >= n) return false;
        uint8_t c = b[(*i)++];
        r |= (uint32_t)(c & 0x7f) << s;
        if (!(c & 0x80)) { *v = r; return true; }
    }
    return false;
}
static bool id_ok(const char *id)
{
    size_t n = strlen(id);
    if (!n || n > FIG_WASM_ID_MAX || id[0] < 'a' || id[0] > 'z') return false;
    for (size_t i = 0; i < n; i++) { char c = id[i]; if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false; }
    return true;
}
/// The manifest's fields into m (no gen, size or crc yet). NULL, or why not.
static const char *manifest_read(const uint8_t *b, uint32_t n, manifest_t *m)
{
    if (n < 8 || memcmp(b, "\0asm\1\0\0\0", 8)) return "it isn't a WebAssembly module";
    memset(m, 0, sizeof *m);
    uint32_t i = 8;
    const char *sec = NULL; uint32_t secn = 0;
    while (i < n) {
        uint8_t id = b[i++];
        uint32_t len, end;
        if (!leb(b, n, &i, &len) || len > n - i) return "it's cut short";
        end = i + len;
        // WAMR runs a start function, and the exports below, inside instantiate, where no instruction limit applies
        if (id == 8) return "it has a start function, which figOS doesn't run";
        if (id == 7) {
            uint32_t ne, j = i;
            if (!leb(b, end, &j, &ne)) return "a section is damaged";
            for (uint32_t k = 0; k < ne; k++) {
                uint32_t nl, idx;
                if (!leb(b, end, &j, &nl) || nl > end - j || end - j - nl < 1) return "a section is damaged";
                const char *nm = (const char *)b + j;
                if ((nl == 18 && !memcmp(nm, "__post_instantiate", 18)) || (nl == 17 && !memcmp(nm, "__wasm_call_ctors", 17))
                    || (nl == 11 && !memcmp(nm, "_initialize", 11)))
                    return "it has a start function, which figOS doesn't run";
                j += nl + 1;                             // (the name, then the export's kind)
                if (!leb(b, end, &j, &idx)) return "a section is damaged";
            }
        }
        if (id == 0) {
            uint32_t nl, j = i;
            if (!leb(b, end, &j, &nl) || nl > end - j) return "a section is damaged";
            if (nl == 9 && !memcmp(b + j, "figos_app", 9)) { sec = (const char *)b + j + nl; secn = end - (j + nl); }
        }
        i = end;
    }
    if (!sec) return "it has no figOS manifest (FIG_APP in figos_app.h)";
    char abi[8] = "", seed[16] = "", icon[24] = "";
    for (uint32_t p = 0; p < secn;) {
        uint32_t q = p;
        while (q < secn && sec[q] != '\n') q++;
        const char *l = sec + p; uint32_t ln = q - p;
        const char *eq = memchr(l, '=', ln);
        if (eq) {
            uint32_t kn = (uint32_t)(eq - l), vn = ln - kn - 1;
            char *dst = NULL; uint32_t cap = 0;
            if (kn == 3 && !memcmp(l, "abi", 3)) { dst = abi; cap = sizeof abi; }
            else if (kn == 2 && !memcmp(l, "id", 2)) { dst = m->id; cap = sizeof m->id; }
            else if (kn == 4 && !memcmp(l, "name", 4)) { dst = m->name; cap = sizeof m->name; }
            else if (kn == 4 && !memcmp(l, "seed", 4)) { dst = seed; cap = sizeof seed; }
            else if (kn == 4 && !memcmp(l, "icon", 4)) { dst = icon; cap = sizeof icon; }
            if (dst) { if (vn >= cap) return "a manifest field is too long"; memcpy(dst, eq + 1, vn); dst[vn] = 0; }
        }
        p = q + 1;
    }
    if (strcmp(abi, "1")) return "it was built for another figOS (ABI)";
    if (!id_ok(m->id)) return "its id must be a-z, 0-9, _ or - (a letter first, at most 15)";
    if (!m->name[0]) return "it has no name";
    for (char *p = m->name; *p; p++) if ((unsigned char)*p < ' ') return "its name has a control character";
    char *endp;
    unsigned long sv = strtoul(seed, &endp, 16);
    if (!seed[0] || *endp || sv > 0xFFFFFF) return "its seed must be a colour in hex (D97757)";
    m->seed = (uint32_t)sv;
    m->icon = FIG_ICON_APPS;
    for (int k = 0; k < NICONS; k++) if (!strcmp(icon, ICONS[k].name)) m->icon = (int16_t)ICONS[k].icon;
    return NULL;
}

// ----- its icon's artwork: the custom section "figos_icon" (FIG_ICON; tools/gen-app-icons.py writes it) -----
// u8 1, u8 sizes, u16 colours, colours × u32 0xRRGGBB (the first: the disc), then per size, largest first, u8 d, x, y, w,
// h and w × h palette indices. Copied out of the module: the launcher shows it with the app unloaded.
struct art { fig_app_icon_t ic; uint32_t pal[256]; uint8_t px[]; };
void fig__app_icon_forget(const fig_app_icon_t *ic);   // (ui/app_icon.c)
static struct art *art_read(const uint8_t *b, uint32_t n)
{
    const uint8_t *p = NULL, *end = NULL;
    for (uint32_t i = 8, len; i < n; i += len) {
        uint8_t id = b[i++];
        uint32_t nl, j;
        if (!leb(b, n, &i, &len) || len > n - i) return NULL;
        j = i;
        if (id == 0 && leb(b, i + len, &j, &nl) && nl == 10 && nl <= i + len - j && !memcmp(b + j, "figos_icon", 10)) { p = b + j + nl; end = b + i + len; }
    }
    if (!p || end - p < 4 || p[0] != 1) return NULL;
    int nc = p[1], np = p[2] | p[3] << 8;
    p += 4;
    if (nc < 1 || nc > 6 || np < 1 || np > 256 || end - p < np * 4) return NULL;
    struct art *A = heap_caps_calloc(1, sizeof *A + (size_t)(end - p - np * 4), MALLOC_CAP_SPIRAM);
    if (!A) return NULL;
    for (int i = 0; i < np; i++, p += 4) A->pal[i] = p[0] | p[1] << 8 | (uint32_t)p[2] << 16;
    uint8_t *px = A->px;
    A->ic = (fig_app_icon_t){ .disc = A->pal[0], .pal = A->pal, .npal = 256, .nc = (uint8_t)nc };   // (any index is inside pal)
    for (int i = 0; i < nc; i++) {
        if (end - p < 5) goto bad;
        int d = p[0], x = p[1], y = p[2], w = p[3], h = p[4], k = w * h;
        p += 5;
        if (d > 128 || w < 2 || h < 2 || x + w > d || y + h > d || end - p < k) goto bad;
        memcpy(px, p, (size_t)k);
        A->ic.img[i] = (fig_icon_image_t){ (uint8_t)d, { (uint8_t)x, (uint8_t)y, (uint8_t)w, (uint8_t)h, px } };
        px += k; p += k;
    }
    return A;
bad:
    heap_caps_free(A);
    return NULL;
}
/// The slot's artwork from its module's bytes (NULL: none, the slot is freed), in place of what it had.
static void art_set(slot_t *s, const uint8_t *b, uint32_t n)
{
    struct art *was = s->art;
    s->art = b ? art_read(b, n) : NULL;                  // (made before the old one goes: another address, so a frame sees the change)
    s->app.icon_image = s->art ? &s->art->ic : NULL;
    if (was) { fig__app_icon_forget(&was->ic); heap_caps_free(was); }
}

// ----- the slots' callbacks: trampolines, one set per slot -----
static void unload(slot_t *s);
static void suspend(slot_t *s);
static void forget_place(slot_t *s);
static void restore(slot_t *s);
static bool forget_oldest_place(const slot_t *keep);
static bool call(slot_t *s, int x, int argc, uint32_t *args)
{
    if (!s->inst || s->trapped || !s->fn[x]) return false;
    uint32_t argv[8] = { 0 };                        // (room for the arguments and any result: never NULL)
    for (int i = 0; i < argc && i < 8; i++) argv[i] = args[i];
    slot_t *was = cur;
    cur = s;
    // (the always-on face: once a minute, nobody waits, and a watch may run its CPU slower with the screen off)
    deadline = esp_timer_get_time() + BUDGET_MS * (x == X_FACE_AOD ? 4000 : 1000);
    wasm_runtime_set_instruction_count_limit(s->env, BUDGET_OPS);
    int64_t t0 = esp_timer_get_time();
    bool ok = wasm_runtime_call_wasm(s->env, s->fn[x], argc, argv);
    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    s->nCall[x]++; s->usSum[x] += us; if (us > s->usMax[x]) s->usMax[x] = us;
    if (ok && args) args[0] = argv[0];
    cur = was;
    if (!ok) {
        const char *ex = wasm_runtime_get_exception(s->inst);
        ex = ex ? ex : "?";
        const char *why = strstr(ex, "out of bounds") ? "It went outside its memory."
                        : strstr(ex, "unreachable") ? "It hit an error it can't get past."
                        : strstr(ex, "stack overflow") || strstr(ex, "stack exhausted") ? "It ran out of stack."
                        : strstr(ex, "instruction limit") || strstr(ex, "past its time") ? "It took too long to answer."
                        : strstr(ex, "divide by zero") || strstr(ex, "integer overflow") ? "It divided by zero."
                        : "It stopped with an error.";
        snprintf(s->why, sizeof s->why, "%s", why);
        ESP_LOGW(TAG, "%s: trap in %s() after %lu us: %s", s->m.id, XNAME[x], (unsigned long)us, ex);
        s->trapped = true;
    }
    return ok;
}
static uint32_t fbits(float v) { uint32_t u; memcpy(&u, &v, 4); return u; }
static bool load(slot_t *s);
static bool load_room(slot_t *s);

static slot_t *slot_scr(const fig_screen_t *c) { for (int i = 0; S && i < FIG_WASM_MAX; i++) if (S[i].used && c == &S[i].scr) return &S[i]; return NULL; }
bool fig__wasm_no_top(const fig_screen_t *c) { slot_t *s = slot_scr(c); return s && !s->fn[X_TOP_PRESS]; }
static void t_enter(slot_t *s) { s->edge[0] = 0; s->edgeIcon = -1; if (!s->inst) load_room(s); if (s->inst) s->opened = true; call(s, X_ENTER, 0, NULL); }
static void t_step(slot_t *s, float dt) { uint32_t a[1] = { fbits(dt) }; call(s, X_STEP, 1, a); if (s->list) fig_list_step(s->list, dt); }
static void t_draw(slot_t *s, const fig_xf_t *f, float a)
{
    if (!s->inst || s->trapped) {                     // (a damaged module, or the frame before it closes)
        const char *why = s->damaged ? "This app is damaged. Install it again." : s->noMem ? "Not enough memory. Try again later." : NULL;
        if (why) fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, why, 340, 3, FIG_TEXT_CENTER), f, 63, 200, fig_theme()->onSurfaceVariant, a);
        return;
    }
    curF = f; curA = a;
    call(s, s->fn[X_DRAW] ? X_DRAW : X_FACE_DRAW, 0, NULL);   // (only a face, installed before m.face 2: opened, it shows that)
    curF = NULL;
    if (s->list) fig_list_draw(s->list, f, a);        // over what draw() drew
}
/// Its watch face (x: X_FACE_DRAW, or X_FACE_AOD), loaded when it's first drawn (on the home, or in the picker). false: the
/// OS's face shows instead.
static bool t_face_draw(slot_t *s, int x, const fig_xf_t *f, float a)
{
    if (s->badFace || s->trapped) return false;
    s->drewAt = fig_now();
    if (!s->inst && !s->damaged && s->room != 1 && fig_now() >= s->retryAt && !load(s)) {
        // no memory: the faces the picker has scrolled past and the text cache go (t_frame: never inside a draw), and it
        // tries once more; still none: in 30 s
        if (s->noMem && !s->room) s->room = 1;
        else { s->room = 0; s->retryAt = fig_now() + 30; }
    }
    if (!s->inst || s->trapped) return false;
    s->room = 0;
    s->goneAt = -1;
    const fig_xf_t *was = curF; const float wasA = curA;
    curF = f; curA = a;
    bool ok = call(s, x, 0, NULL);
    curF = was; curA = wasA;
    if (s->trapped) s->badFace = true;                // (t_frame says so, and it's the face no more)
    return ok;
}
/// Its tile's main slot, loaded when the page is first drawn (ponytail: in the swipe that brings it in; load the next page's
/// app ahead if that is seen on a watch).
static void t_tile_draw(slot_t *s, const fig_xf_t *f, float a)
{
    s->tileEdge[0] = 0; s->tileIcon = -1;
    if (!s->inst && !s->badTile && !s->damaged && fig_now() >= s->retryAt && !load(s)) {
        s->retryAt = fig_now() + 30;
        s->loadReq = s->noMem;                        // (t_frame makes room for it: never inside a draw)
    }
    if (s->inst && !s->trapped && !s->badTile) {
        s->goneAt = -1;
        const fig_xf_t *was = curF; const float wasA = curA;
        curF = f; curA = a; tiling = true;
        call(s, X_TILE_DRAW, 0, NULL);
        curF = was; curA = wasA; tiling = false;
        if (!s->trapped) return;
        s->badTile = true;                            // (t_frame says so)
        s->tileEdge[0] = 0;
    }
    const char *why = s->damaged ? "This app is damaged. Install it again." : s->badTile ? "This tile stopped working." : "Not enough memory. Try again later.";
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, why, 340, 3, FIG_TEXT_CENTER), f, 63, 190, fig_theme()->onSurfaceVariant, a);
}
static const char *t_tile_button(slot_t *s, int *icon) { *icon = s->tileIcon; return s->tileEdge[0] ? s->tileEdge : NULL; }
static void t_open(slot_t *s);
static void t_tile_tap(slot_t *s)                     // its button; without a tile_tap() it opens the app
{
    fig_sfx(FIG_SFX_CLICK);
    if (s->inst && s->fn[X_TILE_TAP]) {
        tiling = true;
        if (!call(s, X_TILE_TAP, 0, NULL) && s->trapped) s->badTile = true;
        tiling = false;
        return;
    }
    if (!s->app.on_open) return;
    fig_nav_open_from(FIG_REF_C, FIG_REF_H - 56, 56);
    t_open(s);
}
static void list_row(fig_list_t *L, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    uint32_t v[5] = { (uint32_t)i, fbits(w), fbits(h), fbits(r), pressed ? 1u : 0u };
    curF = f; curA = a;
    call(L->ctx, X_LIST_ROW, 5, v);
    curF = NULL;
}
static void t_tap(slot_t *s, float x, float y)
{
    int i = s->list ? fig_list_hit(s->list, x, y) : -1;
    if (i >= 0) { uint32_t a[1] = { (uint32_t)i }; call(s, X_LIST_TAP, 1, a); return; }
    uint32_t a[2] = { fbits(x), fbits(y) };
    call(s, X_TAP, 2, a);
}
static void t_press(slot_t *s, float x, float y, bool d) { if (s->list) fig_list_press(s->list, x, y, d); uint32_t a[3] = { fbits(x), fbits(y), d ? 1u : 0u }; call(s, X_PRESS, 3, a); }
static bool t_drag(slot_t *s, int ph, int ax, float dx, float dy, float v)
{
    if (s->list && fig_list_drag(s->list, ph, ax, dy)) return true;
    uint32_t a[5] = { (uint32_t)ph, (uint32_t)ax, fbits(dx), fbits(dy), fbits(v) };
    return call(s, X_DRAG, 5, a) && a[0] != 0;
}
static bool t_top_press(slot_t *s) { uint32_t a[1] = { 0 }; return call(s, X_TOP_PRESS, 0, a) && a[0] != 0; }
static const char *t_edge_action(slot_t *s, int *icon, bool *tonal) { if (!s->edge[0] || s->trapped) return NULL; *icon = s->edgeIcon; return s->edge; }
static void t_edge_tap(slot_t *s) { call(s, X_EDGE_TAP, 0, NULL); }
// its top bar and the menu under it, for the slot whose screen is on top (one blind at a time)
// The app whose screen is being drawn or called (recents pictures one that's no longer in front), else the one on top.
static slot_t *front(void) { slot_t *s = slot_scr(fig_nav_current()); return s ? s : slot_scr(fig_nav_top()); }
static fig_menu_t menus[MENUS];
static char mtitle[MENUS][28];
static int m_count(int m) { uint32_t a[1] = { (uint32_t)m }; slot_t *s = front(); int n = s && call(s, X_MENU_COUNT, 1, a) ? (int)a[0] : 0; return n < 0 ? 0 : n > MROWS ? MROWS : n; }
static void m_item(int m, int i, fig_menu_item_t *o)
{
    slot_t *s = front();
    if (!mrow && !(mrow = heap_caps_calloc(MENUS, sizeof *mrow, MALLOC_CAP_SPIRAM))) return;
    if (!s || i < 0 || i >= MROWS) return;
    mcur = &mrow[m][i];
    memset(mcur, 0, sizeof *mcur); mcur->icon = -1;
    uint32_t a[2] = { (uint32_t)m, (uint32_t)i };
    int f = call(s, X_MENU_ITEM, 2, a) ? (int)a[0] : 4, to = f >> 8 & 7;
    static const uint8_t K[8] = { FIG_MENU_CHOICE, FIG_MENU_SWITCH, FIG_MENU_ACTION, FIG_MENU_SUBMENU, FIG_MENU_INFO, FIG_MENU_INFO, FIG_MENU_INFO, FIG_MENU_INFO };
    o->label = mcur->label; o->sub = mcur->sub[0] ? mcur->sub : NULL; o->icon = mcur->icon;
    o->kind = K[f & 7]; o->checked = o->on = f & 8; o->apart = f & 16;
    if (o->kind == FIG_MENU_SUBMENU) {
        if (to <= m) o->kind = FIG_MENU_INFO;         // (deeper only: no menu inside itself)
        else { snprintf(mtitle[to], sizeof mtitle[to], "%s", mcur->label); o->submenu = &menus[to]; }
    }
    mcur = NULL;
}
static void m_pick(int m, int i) { uint32_t a[2] = { (uint32_t)m, (uint32_t)i }; slot_t *s = front(); if (s) call(s, X_MENU_PICK, 2, a); }
#define MENU(m) static int mc##m(void) { return m_count(m); } static void mi##m(int i, fig_menu_item_t *o) { m_item(m, i, o); } static void mp##m(int i) { m_pick(m, i); }
MENU(0) MENU(1) MENU(2) MENU(3) MENU(4) MENU(5) MENU(6) MENU(7)
static const fig_top_bar_t *t_bar(void)
{
    slot_t *s = front();
    static fig_top_bar_t b;
    if (!s) s = slot_scr(fig_nav_current());          // (under a transition: the screen being drawn)
    if (!s || !s->bar[0] || !s->fn[X_MENU_COUNT] || !s->fn[X_MENU_ITEM] || !s->fn[X_MENU_PICK]) return NULL;
    static int (*const C[MENUS])(void) = { mc0, mc1, mc2, mc3, mc4, mc5, mc6, mc7 };
    static void (*const I[MENUS])(int, fig_menu_item_t *) = { mi0, mi1, mi2, mi3, mi4, mi5, mi6, mi7 };
    static void (*const P[MENUS])(int) = { mp0, mp1, mp2, mp3, mp4, mp5, mp6, mp7 };
    for (int m = 0; m < MENUS; m++) menus[m] = (fig_menu_t){ .app = &s->app, .title = m ? mtitle[m] : s->m.name, .count = C[m], .item = I[m], .pick = P[m] };
    b = (fig_top_bar_t){ .n = s->barTime ? 2 : 1, .slot = { { .kind = FIG_SLOT_BLIND, .icon = s->barIcon, .label = s->bar, .menu = &menus[0] }, { .kind = FIG_SLOT_TIME } } };
    return &b;
}
static bool t_rotary(int d) { slot_t *s = front(); uint32_t a[1] = { (uint32_t)d }; return s && call(s, X_ROTARY, 1, a) && a[0] != 0; }
static bool t_comp(slot_t *s, fig_comp_data_t *d)
{
    s->comp.set = false;
    if (!s->used || !call(s, X_FACE, 0, NULL)) return false;
    if (!s->comp.set) { d->type = FIG_COMP_EMPTY; return true; }
    d->icon = s->comp.icon; d->value = s->comp.v; d->min = s->comp.lo; d->max = s->comp.hi; d->count_to = s->comp.count_to;
    snprintf(d->text, sizeof d->text, "%s", s->comp.text);
    return true;
}
static void t_open(slot_t *s) { fig_nav_push(&s->scr, FIG_ENTER_PUSH); }
static void make_room(void);
static void t_frame(slot_t *s, float dt)
{
    if (s->room == 1) { make_room(); fig__recents_let_go(); s->room = 2; }
    if (s->trapped || s->closeReq) {                 // close it here, on the frame loop (never inside a draw)
        if (fig_nav_moving()) return;                 // (a transition: nav takes no back now; the next frame)
        bool trapped = s->trapped;
        s->closeReq = false;
        s->opened = false;                           // it closed itself, or broke: next time from the start
        if (trapped && s->badFace) fig_face_app_set(&s->app, false);   // (nothing when it wasn't the face)
        if (fig_nav_on_stack(&s->scr)) {
            if (fig_nav_top() == &s->scr && fig_nav_depth() > 1) fig_nav_back();
            else fig_nav_home();
        }
        if (trapped) {
            char title[48];
            snprintf(title, sizeof title, "%s stopped", s->m.name);
            fig_notify(NULL, title, s->why, NULL, NULL);
            unload(s);
        }
        return;
    }
    if (s->imu && (fig_app_foreground() != &s->app || fig_locked())) imu_off(s);
    if (!s->inst) {                                  // an updated app with background work: loaded once its old screen went; a tile that found no memory
        if (s->loadReq && !fig_nav_on_stack(&s->scr)) { s->loadReq = false; load_room(s); }
        return;
    }
    if (s->fn[X_FRAME]) { uint32_t a[1] = { fbits(dt) }; call(s, X_FRAME, 1, a); return; }
    // nothing to run in the background: unloaded a while after its screen went (PSRAM back), loaded again on open
    if (fig_nav_on_stack(&s->scr) || fig_face_app() == &s->app) s->goneAt = -1;
    else if (s->goneAt < 0) s->goneAt = fig_now();
    // (goneAt right after its last drawing as a face: the picker scrolled past it, or closed on another)
    else if (fig_now() - s->goneAt > (s->drewAt && s->goneAt - s->drewAt < 0.5 ? FACE_UNLOAD_S : IDLE_UNLOAD_S)) suspend(s);
}

#define T(k) \
    static void e##k(void) { t_enter(&S[k]); } \
    static void st##k(float dt) { t_step(&S[k], dt); } \
    static void d##k(const fig_xf_t *f, float a) { t_draw(&S[k], f, a); } \
    static void ta##k(float x, float y) { t_tap(&S[k], x, y); } \
    static void p##k(float x, float y, bool d) { t_press(&S[k], x, y, d); } \
    static bool dr##k(int ph, int ax, float dx, float dy, float v) { return t_drag(&S[k], ph, ax, dx, dy, v); } \
    static bool tp##k(void) { return t_top_press(&S[k]); } \
    static const char *ea##k(int *i, bool *t) { return t_edge_action(&S[k], i, t); } \
    static void et##k(void) { t_edge_tap(&S[k]); } \
    static void o##k(void) { t_open(&S[k]); } \
    static void f##k(float dt) { t_frame(&S[k], dt); } \
    static bool g##k(fig_comp_type_t t, fig_comp_data_t *d) { (void)t; return t_comp(&S[k], d); } \
    static bool fd##k(const fig_xf_t *f, float a) { return t_face_draw(&S[k], X_FACE_DRAW, f, a); } \
    static bool fa##k(const fig_xf_t *f, float a) { return t_face_draw(&S[k], X_FACE_AOD, f, a); } \
    static bool fm##k(const fig_xf_t *f, float a) { return t_face_draw(&S[k], X_FACE_MOVING, f, a); } \
    static void td##k(const fig_xf_t *f, float a) { t_tile_draw(&S[k], f, a); } \
    static const char *tb##k(int *i) { return t_tile_button(&S[k], i); } \
    static void tt##k(void) { t_tile_tap(&S[k]); }
T(0) T(1) T(2) T(3) T(4) T(5) T(6) T(7) T(8) T(9) T(10) T(11) T(12) T(13) T(14) T(15)
T(16) T(17) T(18) T(19) T(20) T(21) T(22) T(23) T(24) T(25) T(26) T(27) T(28) T(29) T(30) T(31)
_Static_assert(FIG_WASM_MAX == 32, "one T(k) and R(k) a slot");
#define R(k) { e##k, st##k, d##k, ta##k, p##k, dr##k, tp##k, ea##k, et##k, o##k, f##k, g##k, fd##k, fa##k, fm##k, { .draw = td##k, .button = tb##k, .on_button = tt##k } }
static const struct {
    void (*enter)(void); void (*step)(float); void (*draw)(const fig_xf_t *, float); void (*tap)(float, float);
    void (*press)(float, float, bool); bool (*drag)(int, int, float, float, float); bool (*top_press)(void);
    const char *(*edge_action)(int *, bool *); void (*edge_tap)(void); void (*open)(void); void (*frame)(float);
    bool (*comp)(fig_comp_type_t, fig_comp_data_t *); bool (*face_draw)(const fig_xf_t *, float); bool (*face_aod)(const fig_xf_t *, float);
    bool (*face_moving)(const fig_xf_t *, float);
    fig_tile_t tile;
} TR[FIG_WASM_MAX] = {
    R(0), R(1), R(2), R(3), R(4), R(5), R(6), R(7), R(8), R(9), R(10), R(11), R(12), R(13), R(14), R(15),
    R(16), R(17), R(18), R(19), R(20), R(21), R(22), R(23), R(24), R(25), R(26), R(27), R(28), R(29), R(30), R(31),
};

/// Its face for the picker, and its tile; a face only (m.face 2) doesn't open, so the launcher leaves it out.
static void face_fill(slot_t *s)
{
    int k = (int)(s - S);
    s->app.face_draw = s->m.face ? TR[k].face_draw : NULL;
    s->app.face_aod = s->m.face ? TR[k].face_aod : NULL;             // (false without the export: known only once loaded)
    s->app.face_moving = s->m.face ? TR[k].face_moving : NULL;       // (the same)
    s->app.on_open = s->m.face == 2 ? NULL : TR[k].open;
    s->tile = TR[k].tile;
    s->app.tile = s->m.bg & BG_TILE ? &s->tile : NULL;
}
static void slot_fill(slot_t *s)
{
    int k = (int)(s - S);
    s->app = (fig_app_t){ .id = s->m.id, .name = s->m.name, .icon = s->m.icon, .seed = s->m.seed,
                          .on_frame = TR[k].frame };
    face_fill(s);
    s->scr = (fig_screen_t){ .name = s->m.id, .app = &s->app, .enter = TR[k].enter, .step = TR[k].step, .draw = TR[k].draw,
                             .tap = TR[k].tap, .press = TR[k].press, .drag = TR[k].drag, .top_press = TR[k].top_press,
                             .edge_action = TR[k].edge_action, .edge_tap = TR[k].edge_tap, .top_bar = t_bar, .rotary = t_rotary };
    s->bar[0] = 0;
    // its value for the faces (an app with a face())
    snprintf(s->provId, sizeof s->provId, "%s.value", s->m.id);
    s->prov = (fig_comp_provider_t){ .id = s->provId, .name = s->m.name, .types = FIG_COMP_T(FIG_COMP_RANGED_VALUE) | FIG_COMP_T(FIG_COMP_SHORT_TEXT), .get = TR[k].comp };
    s->provs[0] = &s->prov; s->provs[1] = NULL;
    s->goneAt = -1;
}

// ----- the store -----
static fstore_t *store(void) { return fig__store(); }
static void mkey(char k[FSTORE_KEY], const char *id) { snprintf(k, FSTORE_KEY, "a.%.15s", id); }
static void ckey(char k[FSTORE_KEY], const char *id, uint32_t gen, int n)   // "c." id (≤ 15) "." gen "." n: ≤ 30 bytes
{
    snprintf(k, FSTORE_KEY, "c.%.15s.%08lx.%03u", id, (unsigned long)gen, (unsigned)n % 1000u);
}
static int nchunks(uint32_t size) { return (int)((size + CHUNK - 1) / CHUNK); }
/// A manifest from flash: today's record, or one written before the version (version 0). false: none, or not one.
static bool manifest_get(const char *key, manifest_t *m)
{
    memset(m, 0, sizeof *m);
    int n = fstore_get(store(), OWNER, key, m, sizeof *m);
    if ((n != (int)sizeof *m && n != (int)MANIFEST_V0) || m->magic != MAGIC) return false;
    if (n == (int)MANIFEST_V0) m->version = 0;
    return true;
}

/// The module's bytes, read and checked (size and CRC against the manifest). NULL: missing or damaged, or no memory (*nomem).
static uint8_t *module_read(const manifest_t *m, bool *nomem)
{
    fstore_t *st = store();
    if (!st || !m->size || m->size > FIG_WASM_SIZE_MAX) return NULL;
    uint8_t *b = heap_caps_malloc(m->size, MALLOC_CAP_SPIRAM);
    if (!b) { *nomem = true; return NULL; }
    for (int i = 0, n = nchunks(m->size); i < n; i++) {
        char k[FSTORE_KEY];
        ckey(k, m->id, m->gen, i);
        uint32_t want = i < n - 1 ? CHUNK : m->size - (uint32_t)i * CHUNK;
        if (fstore_get(st, OWNER, k, b + (size_t)i * CHUNK, (int)want) != (int)want) { heap_caps_free(b); return NULL; }
    }
    if (esp_rom_crc32_le(0, b, m->size) != m->crc) { heap_caps_free(b); return NULL; }
    return b;
}

static void unload(slot_t *s)
{
    if (s->env) wasm_runtime_destroy_exec_env(s->env);
    fig_hr_stop(&s->app); fig_gps_stop(&s->app); if (micOf == s) { size_t n; fig_mic_stop(&s->app, &n); micOf = NULL; } imu_off(s); ongoing_off(s);
    if (!s->snap) { heap_caps_free(s->list); s->list = NULL; }   // (a suspended app keeps its list, and where it was)
    if (rpc && rpc->to == s) { rpc->to = NULL; rpc->n = 0; }   // (its holds go with it: the slot is reused)
    if (s->inst) wasm_runtime_deinstantiate(s->inst);
    if (s->mod) wasm_runtime_unload(s->mod);
    heap_caps_free(s->code);
    s->env = NULL; s->inst = NULL; s->mod = NULL; s->code = NULL;
    memset(s->fn, 0, sizeof s->fn);
    s->trapped = false;
    s->opened = false;
    s->goneAt = -1;
}

// ----- suspending, as a phone does: an app unloaded for its memory keeps its place. Its linear memory (all its state;
// apps rest between callbacks) is kept packed in PSRAM, mostly a few KB, and put back over the fresh instance when it
// loads again. Gone on a restart, when closed from the recent apps, on an update or an uninstall -----

/// memory as { u32 zeros, u32 n, n bytes } runs; into out (NULL: only measured). The packed size.
static size_t pack(const uint8_t *m, size_t len, uint8_t *out)
{
    size_t i = 0, o = 0;
    while (i < len) {
        size_t z = i;
        while (z < len && !m[z]) z++;
        size_t e = z, run = 0;                        // the bytes kept: up to the next 16 zeros
        while (e < len && run < 16) run = m[e++] ? 0 : run + 1;
        e -= run;
        const uint32_t h[2] = { (uint32_t)(z - i), (uint32_t)(e - z) };
        if (out) { memcpy(out + o, h, sizeof h); memcpy(out + o + sizeof h, m + z, e - z); }
        o += sizeof h + (e - z);
        i = e;
    }
    return o;
}

static uint8_t *memory_of(slot_t *s, size_t *len)
{
    wasm_memory_inst_t mem = wasm_runtime_get_default_memory(s->inst);
    if (!mem) return NULL;
    *len = (size_t)wasm_memory_get_cur_page_count(mem) * (size_t)wasm_memory_get_bytes_per_page(mem);
    return wasm_runtime_addr_app_to_native(s->inst, 0);
}

/// Forget its place (and its list): the next load starts afresh.
static void forget_place(slot_t *s)
{
    if (s->snap) { heap_caps_free(s->list); s->list = NULL; }   // (a loaded app's list is its own: unload frees it)
    heap_caps_free(s->snap);
    s->snap = NULL;
    s->opened = false;
}

/// The place kept the longest given up for memory; false: none kept.
static bool forget_oldest_place(const slot_t *keep)
{
    slot_t *old = NULL;
    for (int i = 0; S && i < FIG_WASM_MAX; i++) if (S[i].used && &S[i] != keep && S[i].snap && !S[i].inst && (!old || S[i].snapAt < old->snapAt)) old = &S[i];
    if (old) forget_place(old);
    return old != NULL;
}

static void suspend(slot_t *s)
{
    size_t len = 0;
    const uint8_t *m = s->inst && s->opened && !s->trapped ? memory_of(s, &len) : NULL;
    if (m) {
        size_t n = pack(m, len, NULL);
        if (n <= SNAP_MAX && (s->snap = heap_caps_malloc(n, MALLOC_CAP_SPIRAM))) {
            pack(m, len, s->snap);
            s->snapLen = (uint32_t)len;
            s->snapAt = fig_now();
        }
    }
    unload(s);
}

static void restore(slot_t *s)
{
    size_t len = 0;
    uint8_t *m = memory_of(s, &len);
    if (m && len < s->snapLen) {                       // it had grown
        wasm_memory_inst_t mem = wasm_runtime_get_default_memory(s->inst);
        uint64_t page = wasm_memory_get_bytes_per_page(mem);
        if (wasm_runtime_enlarge_memory(s->inst, (s->snapLen - len) / page)) m = memory_of(s, &len);
    }
    if (m && len == s->snapLen) {
        const uint8_t *in = s->snap;
        memset(m, 0, len);
        for (size_t i = 0; i < len;) {
            uint32_t h[2];
            memcpy(h, in, sizeof h);
            memcpy(m + i + h[0], in + sizeof h, h[1]);
            i += (size_t)h[0] + h[1];
            in += sizeof h + h[1];
        }
        s->opened = true;
    } else { heap_caps_free(s->list); s->list = NULL; }
    heap_caps_free(s->snap);
    s->snap = NULL;
}

static bool sig_ok(wasm_module_inst_t inst, wasm_function_inst_t f, const char *sig)
{
    const char *colon = strchr(sig, ':');
    uint32_t np = (uint32_t)(colon - sig), nr = (uint32_t)strlen(colon + 1);
    if (wasm_func_get_param_count(f, inst) != np || wasm_func_get_result_count(f, inst) != nr) return false;
    wasm_valkind_t t[8];
    wasm_func_get_param_types(f, inst, t);
    for (uint32_t i = 0; i < np; i++) if (t[i] != (sig[i] == 'i' ? WASM_I32 : WASM_F32)) return false;
    wasm_func_get_result_types(f, inst, t);
    for (uint32_t i = 0; i < nr; i++) if (t[i] != (colon[1 + i] == 'i' ? WASM_I32 : WASM_F32)) return false;
    return true;
}

static const char NO_MEM[] = "there isn't enough memory for it now";
static bool err_mem(const char *err) { return strstr(err, "allocate") != NULL; }   // (every WAMR message of a failed allocation has the word)

/// The module without its custom sections (WAMR reads none; the icon's was copied, art_set), moved up in place: 20 KB of
/// Tilt Maze's 48. Its new size. A section that doesn't parse stays with all after it, for WAMR to refuse.
static uint32_t strip(uint8_t *b, uint32_t n)
{
    uint32_t i = 8, o = 8;
    if (n < 8) return n;
    while (i < n) {
        uint32_t at = i, len;
        uint8_t id = b[i++];
        bool ok = leb(b, n, &i, &len) && len <= n - i;
        i = ok ? i + len : n;
        if (ok && id == 0) continue;
        memmove(b + o, b + at, i - at);
        o += i - at;
    }
    return o;
}

/// Loads, checks and instantiates a module from its bytes (taken: freed with the slot, or on failure); runs its start()
/// when asked. NULL, or why not (NO_MEM: nothing wrong with the module).
static const char *open_module(slot_t *s, uint8_t *code, uint32_t size, bool run_start)
{
    char err[128] = "";
    if (!runtime()) { heap_caps_free(code); return NO_MEM; }   // (all its start does is allocate)
    size = strip(code, size);
    uint8_t *less = heap_caps_realloc(code, size, MALLOC_CAP_SPIRAM);
    if (less) code = less;
    s->code = code;
    s->mod = wasm_runtime_load(code, size, err, sizeof err);
    if (!s->mod) { ESP_LOGW(TAG, "%s: load: %s", s->m.id, err); unload(s); return err_mem(err) ? NO_MEM : "it isn't a valid module"; }
    // every import is one figOS has (ABI 1), with its signature: a module that needs anything else is refused, not
    // trapped later
    int ni = wasm_runtime_get_import_count(s->mod);
    for (int i = 0; i < ni; i++) {
        wasm_import_t im;
        wasm_runtime_get_import_type(s->mod, i, &im);
        bool known = im.kind == WASM_IMPORT_EXPORT_KIND_FUNC && im.module_name && !strcmp(im.module_name, "figos") && im.linked;
        if (!known) {
            ESP_LOGW(TAG, "%s: imports %s.%s, which figOS doesn't have (or with another signature)", s->m.id,
                     im.module_name ? im.module_name : "?", im.name ? im.name : "?");
            unload(s);
            return "it needs something figOS doesn't have";
        }
    }
    InstantiationArgs ia;
    memset(&ia, 0, sizeof ia);
    ia.default_stack_size = STACK;
    ia.host_managed_heap_size = 0;
    ia.max_memory_pages = MEM_PAGES_MAX;
    s->inst = wasm_runtime_instantiate_ex(s->mod, &ia, err, sizeof err);
    if (!s->inst) { ESP_LOGW(TAG, "%s: instantiate: %s", s->m.id, err); unload(s); return err_mem(err) ? NO_MEM : "it asks for more memory than an app gets (256 KB)"; }
    wasm_memory_inst_t mem = wasm_runtime_get_default_memory(s->inst);
    if (mem && wasm_memory_get_cur_page_count(mem) > MEM_PAGES_MAX) { unload(s); return "it asks for more memory than an app gets (256 KB)"; }
    s->env = wasm_runtime_create_exec_env(s->inst, STACK);
    if (!s->env) { unload(s); return NO_MEM; }
    wasm_runtime_set_user_data(s->env, s);
    for (int x = 0; x < NX; x++) {
        s->fn[x] = wasm_runtime_lookup_function(s->inst, XNAME[x]);
        if (s->fn[x] && !sig_ok(s->inst, s->fn[x], XSIG[x])) {
            ESP_LOGW(TAG, "%s: its %s() has another signature than figos_app.h's", s->m.id, XNAME[x]);
            unload(s);
            return "one of its callbacks has the wrong signature (figos_app.h)";
        }
    }
    s->trapped = false;
    if (run_start && s->fn[X_START]) {
        call(s, X_START, 0, NULL);
        if (s->trapped) snprintf(s->why, sizeof s->why, "It stopped as it started.");
    }
    return NULL;
}
static uint8_t face_kind(const slot_t *s) { return !s->fn[X_FACE_DRAW] ? 0 : s->fn[X_DRAW] ? 1 : 2; }
static bool load(slot_t *s)
{
    if (s->inst) return true;
    if (s->damaged) return false;
    s->noMem = false;
    uint8_t *b = module_read(&s->m, &s->noMem);
    if (s->noMem) { ESP_LOGW(TAG, "%s: %s", s->m.id, NO_MEM); return false; }
    if (!b) { s->damaged = true; ESP_LOGW(TAG, "%s: its module is missing or damaged: not run", s->m.id); return false; }
    if (!s->art) art_set(s, b, s->m.size);
    const char *why = open_module(s, b, s->m.size, true);
    if (why) { ESP_LOGW(TAG, "%s: %s", s->m.id, why); s->noMem = why == NO_MEM; s->damaged = !s->noMem; return false; }
    if (s->m.face == 1 && face_kind(s) == 2) { s->m.face = 2; face_fill(s); }   // (a record from before 2)
    if (s->snap) restore(s);                              // over what start() set up: where it was
    if (s->fn[X_FACE] && s->fn[X_FRAME] && !s->app.complications) { s->app.complications = s->provs; fig_comp_changed(NULL); }
    return true;
}
/// Unloads it when nothing needs it now: no frame() of its own, not on the stack, not the face (a trapped one: t_frame says so).
static void rest(slot_t *s)
{
    if (s->used && s->inst && !s->trapped && !s->fn[X_FRAME] && !fig_nav_on_stack(&s->scr) && fig_face_app() != &s->app) suspend(s);
}
/// Memory given back for an app: the installed ones only waiting for IDLE_UNLOAD_S, the face picker's pictures while it's away
/// and the text cache (both made again as they're needed). Never inside a draw: a layer being drawn may be in that cache.
static void make_room(void)
{
    for (int i = 0; S && i < FIG_WASM_MAX; i++) rest(&S[i]);
    fig__face_pictures_free();
    text_flush();
}
static bool load_room(slot_t *s)
{
    if (load(s) || !s->noMem) return s->inst != NULL;
    make_room();
    // the recent apps' pictures go last, the oldest first, one at a time until it fits
    bool ok = load(s);
    while (!ok && s->noMem && fig__recents_let_go()) ok = load(s);
    while (!ok && s->noMem && forget_oldest_place(s)) ok = load(s);     // then other apps' kept places, the longest kept first
    return ok;
}

static slot_t *slot_app(const fig_app_t *a) { return fig__wasm_is(a) ? (slot_t *)((char *)a - offsetof(slot_t, app)) : NULL; }
bool fig__wasm_face_load(const fig_app_t *a, bool chosen)
{
    slot_t *s = slot_app(a);
    if (!s) return true;
    if (chosen) { s->badFace = false; s->retryAt = 0; s->room = 0; }
    return !s->badFace && !s->trapped && load_room(s) && !s->trapped;
}
void fig__wasm_face_rest(const fig_app_t *a) { slot_t *s = slot_app(a); if (s) rest(s); }

// ----- the list: manifests at boot, the sweep -----
static slot_t *slot_find(const char *id) { for (int i = 0; S && i < FIG_WASM_MAX; i++) if (S[i].used && !strcmp(S[i].m.id, id)) return &S[i]; return NULL; }
static slot_t *slot_free(void) { for (int i = 0; S && i < FIG_WASM_MAX; i++) if (!S[i].used) return &S[i]; return NULL; }

typedef struct { char (*keys)[FSTORE_KEY]; int n, cap; } keylist_t;
static void collect(const char *key, uint32_t len, void *ctx)
{
    keylist_t *L = ctx;
    if (L->n < L->cap) snprintf(L->keys[L->n++], FSTORE_KEY, "%s", key);
}
static int keys_of(const char *prefix, keylist_t *L)
{
    L->n = 0;
    fstore_t *st = store();
    if (!st || !L->keys) return 0;
    fstore_keys(st, OWNER, prefix, collect, L);
    return L->n;
}
/// Deletes keys, 16 a transaction.
static int delete_keys(char (*keys)[FSTORE_KEY], int n)
{
    fstore_t *st = store();
    int e = FIG_OK;
    for (int i = 0; st && i < n; i += FSTORE_TXN_OPS) {
        fstore_op_t ops[FSTORE_TXN_OPS];
        int k = 0;
        for (; k < FSTORE_TXN_OPS && i + k < n; k++) ops[k] = (fstore_op_t){ FSTORE_DEL, keys[i + k], NULL, 0 };
        int r = fstore_commit(st, OWNER, OWNER_QUOTA, ops, k);
        if (r != FIG_OK) e = r;
    }
    return e;
}
/// Chunks that no manifest on flash names (an install cut short, a replaced version): deleted.
static void sweep(void)
{
    keylist_t L = { heap_caps_calloc(FSTORE_MAX_KEYS, FSTORE_KEY, MALLOC_CAP_SPIRAM), 0, FSTORE_MAX_KEYS };
    if (!L.keys) return;
    int n = keys_of("c.", &L), stale = 0;
    for (int i = 0; i < n; i++) {
        char id[FIG_WASM_ID_MAX + 2] = "";
        unsigned long gen = 0;
        const char *p = L.keys[i] + 2, *dot = strchr(p, '.');
        bool keep = false;
        if (dot && dot - p <= FIG_WASM_ID_MAX) {
            memcpy(id, p, (size_t)(dot - p)); id[dot - p] = 0;
            gen = strtoul(dot + 1, NULL, 16);
            // named by the manifest on flash (not only a listed app's: one the list had no room for keeps its chunks)
            char mk[FSTORE_KEY];
            manifest_t m;
            mkey(mk, id);
            if (manifest_get(mk, &m) && m.gen == gen
                && atoi(strrchr(L.keys[i], '.') + 1) < nchunks(m.size)) keep = true;
        }
        if (!keep) memcpy(L.keys[stale++], L.keys[i], FSTORE_KEY);
    }
    if (stale) { ESP_LOGI(TAG, "%d module chunks no app names (an install cut short or a replaced version): removed", stale); delete_keys(L.keys, stale); }
    heap_caps_free(L.keys);
}

/// A built-in app has the id (installed apps can't take it).
/// Another app's settings have the same NVS namespace as id's (fig__settings_ns hashes the id to 32 bits).
static bool ns_taken(const char *id)
{
    char a[16], b[16];
    fig__settings_ns(id, a);
    for (int i = 0; i < fig_app_count(); i++) {
        const fig_app_t *o = fig_app_at(i);
        if (!o || !o->id || !strcmp(o->id, id)) continue;
        fig__settings_ns(o->id, b);
        if (!strcmp(a, b)) return true;
    }
    return false;
}
static bool native_id(const char *id) { const fig_app_t *a = fig__app_any(id); return a && !fig__wasm_is(a); }

void fig__wasm_boot(void)
{
    if (!S) S = heap_caps_calloc(FIG_WASM_MAX, sizeof *S, MALLOC_CAP_SPIRAM);
    if (!S || !store()) return;
    fig_console_add("app", fig__wasm_console);
    keylist_t L = { heap_caps_calloc(FIG_WASM_MAX * 2, FSTORE_KEY, MALLOC_CAP_SPIRAM), 0, FIG_WASM_MAX * 2 };
    int n = keys_of("a.", &L);
    for (int i = 0; i < n; i++) {
        manifest_t m;
        if (!manifest_get(L.keys[i], &m)) continue;
        m.id[FIG_WASM_ID_MAX] = 0; m.name[sizeof m.name - 1] = 0;
        if (!id_ok(m.id) || strcmp(L.keys[i] + 2, m.id) || slot_find(m.id) || native_id(m.id)) continue;
        // a quarantined app isn't loaded, so one that faults at boot can't start a restart loop (recovery.h)
        if (recovery_quarantined(m.id)) { ESP_LOGW(TAG, "%s: quarantined, not loaded", m.id); continue; }
        // a firmware update can bring a built-in app whose settings namespace is this app's: the built-in app keeps
        // it, and this one stays off with its data kept
        if (ns_taken(m.id)) { ESP_LOGE(TAG, "%s: its settings clash with another app's: not loaded", m.id); continue; }
        slot_t *s = slot_free();
        if (!s) break;
        memset(s, 0, sizeof *s);
        s->used = true; s->m = m;
        slot_fill(s);
        if (fig_app_register(&s->app) != FIG_OK) { s->used = false; continue; }
        // an app with background work (frame or start) runs from boot; the others load when opened
        if (!(s->m.bg & BG_RUN)) {                                   // (its icon now: the launcher shows it before it's ever opened)
            bool nomem = false;
            uint8_t *b = module_read(&s->m, &nomem);
            if (b) { art_set(s, b, s->m.size); heap_caps_free(b); }
            continue;
        }
        load(s);
        // only start() to run: unloaded now, not after IDLE_UNLOAD_S (32 at ~86 KB each would fill the PSRAM at boot);
        // a trapped one stays for t_frame to report
        if (!s->fn[X_FRAME] && !s->trapped) unload(s);
    }
    heap_caps_free(L.keys);
    sweep();
    int k = 0;
    for (int i = 0; i < FIG_WASM_MAX; i++) if (S[i].used) k++;
    if (k) ESP_LOGI(TAG, "%d installed apps", k);
}

// ----- install and uninstall (on the frame loop) -----
// (the host's test cuts the power at a step: tools/host/src/wasm_test.c; the board never does)
#define CUT_MANIFEST 1000
#define CUT_UNLIST 1001
#ifdef HOST
extern bool fig__wasm_cut(int step);
#define CUT(step) fig__wasm_cut(step)
#else
#define CUT(step) false
#endif
const char *fig__wasm_install(const uint8_t *bytes, uint32_t size, uint32_t version, char *id_out, int id_cap)
{
    if (!S) S = heap_caps_calloc(FIG_WASM_MAX, sizeof *S, MALLOC_CAP_SPIRAM);
    fstore_t *st = store();
    if (!S || !st) return "there's no storage for apps (safe mode or an old partition layout)";
    if (!size || size > FIG_WASM_SIZE_MAX) return "it's bigger than an app may be (256 KB)";
    manifest_t m;
    const char *why = manifest_read(bytes, size, &m);
    if (why) return why;
    if (id_out) snprintf(id_out, (size_t)id_cap, "%s", m.id);
    if (native_id(m.id)) return "a built-in app has that id";
    if (ns_taken(m.id)) return "its id clashes with another app's settings: rename it";
    slot_t *old = slot_find(m.id);
    if (!old && !slot_free()) return "32 apps are installed: remove one first";
    if (!old && fig_app_count() >= FIG_APPS_MAX) return "the device holds no more apps";
    // a trial of the module (it loads, validates, links every import and instantiates; its start() isn't run) before
    // anything is written
    {
        slot_t t;
        memset(&t, 0, sizeof t);
        t.m = m;
        const char *bad = NO_MEM;
        for (int k = 0; k < 2 && bad == NO_MEM; k++) {
            if (k) { make_room(); while (fig__recents_let_go()) {} }
            uint8_t *c = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
            if (!c) continue;
            memcpy(c, bytes, size);
            bad = open_module(&t, c, size, false);
        }
        if (bad) return bad;
        m.face = face_kind(&t);
        m.bg = (t.fn[X_FRAME] || t.fn[X_START] ? BG_RUN : 0) | (t.fn[X_TILE_DRAW] ? BG_TILE : 0);
        unload(&t);
    }
    // the chunks under a new generation, then the manifest: one record, the moment it's installed
    m.magic = MAGIC;
    m.version = version;
    m.size = size;
    m.crc = esp_rom_crc32_le(0, bytes, size);
    m.gen = (old ? old->m.gen + 1 : 1) ^ (m.crc & 0xffff0000u);
    if (old && m.gen == old->m.gen) m.gen++;
    int n = nchunks(size);
    char (*keys)[FSTORE_KEY] = heap_caps_calloc((size_t)n, FSTORE_KEY, MALLOC_CAP_SPIRAM);
    if (!keys) return "no memory to install it";
    for (int i = 0; i < n; i++) ckey(keys[i], m.id, m.gen, i);
    int e = FIG_OK;
    for (int i = 0; i < n && e == FIG_OK; i += 4) {      // 4 chunks a transaction (≤ 16 KB)
        fstore_op_t ops[4];
        int k = 0;
        for (; k < 4 && i + k < n; k++) {
            uint32_t off = (uint32_t)(i + k) * CHUNK, len = size - off < CHUNK ? size - off : CHUNK;
            ops[k] = (fstore_op_t){ FSTORE_PUT, keys[i + k], bytes + off, len };
        }
        e = fstore_commit(st, OWNER, OWNER_QUOTA, ops, k);
        if (e == FIG_OK && CUT(i + k)) { heap_caps_free(keys); return "(test) the power was cut"; }
    }
    if (e != FIG_OK) {
        delete_keys(keys, n);                        // (what was written: nothing names it, so the sweep would too)
        heap_caps_free(keys);
        return e == FIG_ERR_QUOTA || e == FIG_ERR_FULL ? "the device's storage for apps is full" : "it couldn't be written to flash";
    }
    char mk[FSTORE_KEY];
    mkey(mk, m.id);
    fstore_op_t mop = { FSTORE_PUT, mk, &m, sizeof m };
    e = fstore_commit(st, OWNER, OWNER_QUOTA, &mop, 1);
    if (e != FIG_OK) { delete_keys(keys, n); heap_caps_free(keys); return "it couldn't be written to flash"; }
    heap_caps_free(keys);
    if (CUT(CUT_MANIFEST)) return "(test) the power was cut";
    // installed: the old version's chunks go, the slot takes the new one
    if (old) {
        manifest_t was = old->m;
        if (fig_nav_on_stack(&old->scr)) fig_nav_home();
        forget_place(old);                                   // (the new version's memory is laid out anew)
        unload(old);
        int on = nchunks(was.size);
        char (*ok)[FSTORE_KEY] = heap_caps_calloc((size_t)on, FSTORE_KEY, MALLOC_CAP_SPIRAM);
        if (ok) { for (int i = 0; i < on; i++) ckey(ok[i], was.id, was.gen, i); delete_keys(ok, on); heap_caps_free(ok); }
        old->m = m;
        fig__face_picture_drop(&old->app);
        old->damaged = old->badFace = old->badTile = false; old->retryAt = 0;
        if (!m.face) fig_face_app_set(&old->app, false);      // (it was the face, and can't be now)
        face_fill(old);
        old->app.name = old->m.name; old->app.icon = old->m.icon; old->app.seed = old->m.seed;
        art_set(old, bytes, size);
        ESP_LOGI(TAG, "%s: updated (%lu bytes, v%lu)", m.id, (unsigned long)size, (unsigned long)version);
        if (m.bg & BG_RUN) { if (fig_nav_on_stack(&old->scr)) old->loadReq = true; else load_room(old); }
        return NULL;
    }
    slot_t *s = slot_free();
    memset(s, 0, sizeof *s);
    s->used = true; s->m = m;
    slot_fill(s);
    if (fig_app_register(&s->app) != FIG_OK) { s->used = false; return "the device holds no more apps"; }
    art_set(s, bytes, size);
    ESP_LOGI(TAG, "%s: installed (%lu bytes, v%lu)", m.id, (unsigned long)size, (unsigned long)version);
    if (m.bg & BG_RUN) load_room(s);
    return NULL;
}

const char *fig__wasm_uninstall(const char *id)
{
    slot_t *s = slot_find(id ? id : "");
    fstore_t *st = store();
    if (!s) return "no installed app has that id";
    if (!st) return "there's no storage for apps";
    extern const fig_screen_t FIG_SCREEN_APPS, FIG_SCREEN_APP;   // (Settings' app list and page hold app pointers)
    fig_face_app_set(&s->app, false);                    // (it was the face: the OS's is back)
    if (fig_nav_on_stack(&s->scr) || fig_nav_on_stack(&FIG_SCREEN_APPS) || fig_nav_on_stack(&FIG_SCREEN_APP)) fig_nav_jump(NULL);
    forget_place(s);
    unload(s);
    // its data and settings first, while the manifest still lists it: a power cut after this leaves it installed and
    // empty, never uninstalled with its data left for the next app of that id
    char ns[16];
    fig__settings_ns(s->m.id, ns);
    if (fig_store_clear(&s->app) != FIG_OK || !settings_erase_namespace(ns)) return "its data couldn't be removed from flash";
    fig__face_forget(&s->app);
    // and what the user allowed it: the slot's next app, or another of this id, asks for itself
    for (int k = 0; k < FIG_PERM_KINDS; k++)
        if (fig_permission(&s->app, (fig_perm_kind_t)k) != FIG_PERM_ASK) fig__perm_set(&s->app, (fig_perm_kind_t)k, FIG_PERM_ASK);
    char mk[FSTORE_KEY];
    mkey(mk, s->m.id);
    fstore_op_t op = { FSTORE_DEL, mk, NULL, 0 };
    if (fstore_commit(st, OWNER, OWNER_QUOTA, &op, 1) != FIG_OK) return "it couldn't be removed from flash";
    // gone from the list from here (a cut now: the sweep removes the chunks at the next boot)
    if (CUT(CUT_UNLIST)) return "(test) the power was cut";
    fig__app_unregister(&s->app);
    int n = nchunks(s->m.size);
    char (*keys)[FSTORE_KEY] = heap_caps_calloc((size_t)n, FSTORE_KEY, MALLOC_CAP_SPIRAM);
    if (keys) { for (int i = 0; i < n; i++) ckey(keys[i], s->m.id, s->m.gen, i); delete_keys(keys, n); heap_caps_free(keys); }
    ESP_LOGI(TAG, "%s: removed", s->m.id);
    // the slot is free; its app record keeps valid strings and no callbacks (anything that still holds it reads a
    // dead app, never NULL), until a new install takes the slot
    s->used = false; s->damaged = false; s->trapped = false; s->closeReq = false; s->loadReq = false;
    s->app.on_frame = NULL; s->app.on_open = NULL; s->app.tile = NULL; s->app.face_draw = s->app.face_aod = s->app.face_moving = NULL;
    art_set(s, NULL, 0);
    return NULL;
}

int fig__wasm_count(void) { int k = 0; for (int i = 0; S && i < FIG_WASM_MAX; i++) if (S[i].used) k++; return k; }
size_t fig__wasm_bytes(const fig_app_t *a)
{
    slot_t *s = slot_app(a);
    if (!s || !s->inst) return 0;
    wasm_memory_inst_t mem = wasm_runtime_get_default_memory(s->inst);
    return s->m.size + STACK + (mem ? (size_t)wasm_memory_get_cur_page_count(mem) * 65536 : 0);
}
void fig__wasm_close(const fig_app_t *a)
{
    slot_t *s = slot_app(a);
    if (!s || fig_nav_on_stack(&s->scr) || fig_face_app() == a) return;
    s->loadReq = false;
    forget_place(s);
    if (s->inst) unload(s);
}
bool fig__wasm_saved(const fig_app_t *a)
{
    slot_t *s = slot_app(a);
    return s && s->snap;
}
bool fig__wasm_is(const fig_app_t *a) { return S && a && (const void *)a >= (const void *)S && (const void *)a < (const void *)(S + FIG_WASM_MAX); }

// ----- the console: `app list`, `app remove ID`, and an install in pieces from the computer
// (`app begin SIZE CRC [VERSION]`, `app data OFFSET BASE64`…, `app end`); the simulator also reads a file: `app file PATH`.
// The console's task only gathers; the frame loop installs (flash writes) and says the outcome. -----
static uint8_t *rx;                       // the module being received (PSRAM)
static uint32_t rxSize, rxCrc, rxGot, rxVersion;
static int req;                            // 1 install rx, 2 remove reqId, 3 list: written with release, read with acquire
#define REQ_SET(v) __atomic_store_n(&req, (v), __ATOMIC_RELEASE)   // (the console's task and the frame loop: two cores)
#define REQ_GET() __atomic_load_n(&req, __ATOMIC_ACQUIRE)
static char reqId[FIG_WASM_ID_MAX + 2];
static int b64v(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1; }
static void rx_drop(void) { heap_caps_free(rx); rx = NULL; rxSize = rxGot = rxVersion = 0; }
bool fig__wasm_take(uint8_t *bytes, uint32_t size, uint32_t version)
{
    if (REQ_GET()) return false;
    rx_drop();
    rx = bytes; rxSize = rxGot = size; rxVersion = version;
    REQ_SET(1);
    return true;
}
void fig__wasm_console(const char *a, const char *rest)
{
    // (the board passes the first word and the rest; the simulator the whole line in a)
    char line[600];
    snprintf(line, sizeof line, "%s%s%s", a ? a : "", rest ? " " : "", rest ? rest : "");
    char *w = strtok(line, " "), *x = strtok(NULL, " "), *y = strtok(NULL, " "), *z = strtok(NULL, " ");
    if (!w) { printf("@ERR app list|stats ID|remove ID|begin SIZE CRC [VERSION]|data OFFSET BASE64|end\n"); return; }
    if (REQ_GET()) { printf("@ERR app busy\n"); return; }
    if (!strcmp(w, "list")) { REQ_SET(3); printf("@OK app list\n"); return; }
    if (!strcmp(w, "stats") && x) {                  // each callback's calls and time since the last `app stats`
        for (int i = 0; i < FIG_WASM_MAX; i++) {
            slot_t *s = &S[i];
            if (!S || !s->used || strcmp(s->m.id, x)) continue;
            for (int k = 0; k < NX; k++) {
                if (!s->nCall[k]) continue;
                printf("@APP stats %s %s: %lu calls, %llu us average, %lu us at most\n", x, XNAME[k], (unsigned long)s->nCall[k],
                       (unsigned long long)(s->usSum[k] / s->nCall[k]), (unsigned long)s->usMax[k]);
                s->nCall[k] = 0; s->usSum[k] = 0; s->usMax[k] = 0;
            }
            printf("@OK app stats %s\n", x);
            return;
        }
        printf("@ERR app stats %s: not installed\n", x);
        return;
    }
    if (!strcmp(w, "remove") && x) { snprintf(reqId, sizeof reqId, "%s", x); REQ_SET(2); printf("@OK app remove %s\n", reqId); return; }
    if (!strcmp(w, "begin") && x && y) {
        rx_drop();
        rxSize = (uint32_t)strtoul(x, NULL, 10); rxCrc = (uint32_t)strtoul(y, NULL, 16);
        rxVersion = z ? (uint32_t)strtoul(z, NULL, 10) : 0;          // the store's build number (decimal); none: 0
        if (!rxSize || rxSize > FIG_WASM_SIZE_MAX) { printf("@ERR app begin: it's bigger than an app may be (256 KB)\n"); rxSize = 0; return; }
        rx = heap_caps_malloc(rxSize, MALLOC_CAP_SPIRAM);
        if (!rx) { printf("@ERR app begin: no memory\n"); rxSize = 0; return; }
        printf("@OK app begin %lu\n", (unsigned long)rxSize);
        return;
    }
    if (!strcmp(w, "data") && x && y) {
        uint32_t off = (uint32_t)strtoul(x, NULL, 10);
        if (!rx || off != rxGot) { printf("@ERR app data %lu: expected %lu\n", (unsigned long)off, (unsigned long)rxGot); return; }
        int acc = 0, bits = 0;
        for (const char *p = y; *p && *p != '='; p++) {
            int v = b64v((unsigned char)*p);
            if (v < 0) { printf("@ERR app data %lu: not base64\n", (unsigned long)off); return; }
            acc = ((acc << 6) | v) & 0xffffff; bits += 6;
            if (bits >= 8) {
                bits -= 8;
                if (rxGot >= rxSize) { printf("@ERR app data %lu: more than SIZE\n", (unsigned long)off); rx_drop(); return; }
                rx[rxGot++] = (uint8_t)(acc >> bits);
            }
        }
        printf("@OK app data %lu\n", (unsigned long)rxGot);
        return;
    }
    if (!strcmp(w, "end")) {
        if (!rx || rxGot != rxSize) { printf("@ERR app end: %lu of %lu bytes\n", (unsigned long)rxGot, (unsigned long)rxSize); return; }
        if (esp_rom_crc32_le(0, rx, rxSize) != rxCrc) { printf("@ERR app end: the CRC doesn't match (the transfer was damaged)\n"); rx_drop(); return; }
        REQ_SET(1);
        printf("@OK app end\n");
        return;
    }
#ifdef HOST
    if (!strcmp(w, "phone") && x) {                  // a reply of the phone's (R1A…) in hex, as a scenario plays it
        uint8_t m[RPC_MAX]; int n = 0; unsigned v;
        for (; n < RPC_MAX && sscanf(x + 2 * n, "%2x", &v) == 1; n++) { m[n] = (uint8_t)v; if (!x[2 * n + 1]) break; }
        fig__wasm_phone(m, n);
        printf("@OK app phone %d\n", n);
        return;
    }
    if (!strcmp(w, "file") && x) {
        FILE *f = fopen(x, "rb");
        if (!f) { printf("@ERR app file %s: can't read it\n", x); ESP_LOGW(TAG, "can't read %s", x); return; }
        rx_drop();
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        if (n <= 0 || n > FIG_WASM_SIZE_MAX) { fclose(f); printf("@ERR app file: it's bigger than an app may be (256 KB)\n"); ESP_LOGW(TAG, "%s: too big", x); return; }
        rx = heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM);
        rxSize = rxGot = rx ? (uint32_t)fread(rx, 1, (size_t)n, f) : 0;
        fclose(f);
        if (!rx) { printf("@ERR app file: no memory\n"); return; }
        REQ_SET(1);
        printf("@OK app file\n");
        return;
    }
#endif
    printf("@ERR app list|stats ID|remove ID|begin SIZE CRC [VERSION]|data OFFSET BASE64|end\n");
}

/// The console's requests, on the frame loop (os.c calls it each frame).
void fig__wasm_frame(void)
{
    int r = REQ_GET();
    if (!r) return;
    if (r == 1) {
        char id[FIG_WASM_ID_MAX + 2] = "";
        const char *why = fig__wasm_install(rx, rxSize, rxVersion, id, sizeof id);
        if (why) { printf("@APP not installed: %s\n", why); ESP_LOGW(TAG, "not installed: %s", why); }
        else printf("@APP installed %s\n", id);
        rx_drop();
    } else if (r == 2) {
        const char *why = fig__wasm_uninstall(reqId);
        if (why) { printf("@APP not removed: %s\n", why); ESP_LOGW(TAG, "%s not removed: %s", reqId, why); }
        else printf("@APP removed %s\n", reqId);
    } else if (r == 3) {
        int k = 0;
        for (int i = 0; S && i < FIG_WASM_MAX; i++) if (S[i].used) {
            printf("@APP %s \"%s\" %lu bytes v%lu%s%s\n", S[i].m.id, S[i].m.name, (unsigned long)S[i].m.size,
                   (unsigned long)S[i].m.version, S[i].inst ? ", running" : "", S[i].damaged ? ", damaged" : "");
            k++;
        }
        printf("@APP %d installed\n", k);
    }
    fflush(stdout);
    REQ_SET(0);
}

#ifdef HOST
// ----- the host's test (tools/host/src/wasm_test.c): a restart, as the board's boot does it -----
void fig__wasm_test_reboot(void)
{
    for (int i = 0; S && i < FIG_WASM_MAX; i++) if (S[i].used) { forget_place(&S[i]); unload(&S[i]); fig__app_unregister(&S[i].app); art_set(&S[i], NULL, 0); }
    if (S) memset(S, 0, FIG_WASM_MAX * sizeof *S);
    rx_drop();
    REQ_SET(0);
    fig__wasm_boot();
}
/// Loads it (as an open does) and calls an export of no arguments that returns an int: its value, or -1.
int fig__wasm_test_call(const char *id, const char *fn)
{
    slot_t *s = slot_find(id);
    if (!s || !load(s)) return -1;
    wasm_function_inst_t f = wasm_runtime_lookup_function(s->inst, fn);
    uint32_t a[1] = { 0 };
    if (!f || !wasm_runtime_call_wasm(s->env, f, 0, a)) return -1;
    return (int)a[0];
}
/// Opens it as its screen does: is it loaded? And is it loaded now?
bool fig__wasm_test_open(const char *id) { slot_t *s = slot_find(id); return s && load_room(s); }
bool fig__wasm_test_loaded(const char *id) { slot_t *s = slot_find(id); return s && s->inst; }
bool fig__wasm_test_damaged(const char *id) { slot_t *s = slot_find(id); return s && s->damaged; }
bool fig__wasm_test_nomem(const char *id) { slot_t *s = slot_find(id); return s && s->noMem; }
uint32_t fig__wasm_test_gen(const char *id) { slot_t *s = slot_find(id); return s ? s->m.gen : 0; }
uint32_t fig__wasm_test_version(const char *id) { slot_t *s = slot_find(id); return s ? s->m.version : 0; }
/// Writes its manifest back as figOS before the version did (the record without it): an old record.
void fig__wasm_test_old_manifest(const char *id)
{
    slot_t *s = slot_find(id);
    if (!s) return;
    char mk[FSTORE_KEY];
    mkey(mk, id);
    fstore_op_t op = { FSTORE_PUT, mk, &s->m, (uint32_t)MANIFEST_V0 };
    fstore_commit(store(), OWNER, OWNER_QUOTA, &op, 1);
}
int fig__wasm_test_keys(const char *prefix)
{
    keylist_t L = { heap_caps_calloc(FSTORE_MAX_KEYS, FSTORE_KEY, MALLOC_CAP_SPIRAM), 0, FSTORE_MAX_KEYS };
    int n = keys_of(prefix, &L);
    heap_caps_free(L.keys);
    return n;
}
/// Overwrites one chunk with other bytes of the same length (flash damage the CRC must catch).
void fig__wasm_test_damage(const char *id, int chunk)
{
    slot_t *s = slot_find(id);
    if (!s) return;
    char k[FSTORE_KEY];
    ckey(k, id, s->m.gen, chunk);
    uint8_t b[CHUNK];
    int n = fstore_get(store(), OWNER, k, b, sizeof b);
    if (n <= 0) return;
    b[n / 2] ^= 0x5a;
    fstore_op_t op = { FSTORE_PUT, k, b, (uint32_t)n };
    fstore_commit(store(), OWNER, OWNER_QUOTA, &op, 1);
}
#endif
