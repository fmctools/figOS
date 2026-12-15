// Weather: now, the next 12 hours round the dial, today's high and low, for the place picked in the app menu (the OS's
// place, place.h; the board has no GPS). Data from Open-Meteo (open-meteo.com, CC BY 4.0, no key; its free tier is for
// non-commercial use: README), fetched with the OS's HTTPS client (http.h) every 30 minutes, and kept on screen for
// 2 hours: past that the temperature shows "--" (never an old value as if it were now). figOS's reference app for the
// network:
//   main      one reading (the condition's icon and the temperature, the condition, high and low) under the place's
//             name, then the next hours as three columns every three hours (hour, icon, temperature); the top bar: the
//             place as the blind button (its blind: the places, then Settings: Fahrenheit, Refresh, About), no clock. Stale: "--°" and why.
//             (2026-10-17: the ring of 12 hours round the edge is gone: it read as unclear and busy.)
//   face      weather.now (the temperature and the icon; "--" past expiry), a tile (now, high and low)
//
// Settings keys: wx.unit ("f": Fahrenheit). The place: place.name, place.lat, place.lon (the OS's).
#include "weather.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_log.h"
#include "figos.h"

#define REFRESH_S 1800.0                  // every 30 min
#define EXPIRY_S 7200.0                   // shown for 2 h, then "--"
#define HOURS 12

// ===== the data =====

static struct {
    bool have;
    double fetchedAt;                     // fig_now() of the answer
    int offset;                           // the place's UTC offset (s), as Open-Meteo gives it
    float temp, hi, lo;                   // °C
    int code;                             // WMO weather code
    bool day;
    int n;                                // hours
    float t[HOURS];
    uint8_t c[HOURS], d[HOURS];
    int64_t at[HOURS];                    // each hour's start, UTC (s)
    char place[32];                       // the place it's for
} wx;

static int req = -1;                      // the request in flight
static double nextTry;                    // fig_now() of the next fetch
static int fails;
static int placeVer = -1;
static bool fahrenheit;
static char status[48] = "Updating";
static int dataVer;                       // bumps with each answer (the face, the lists)

static bool fresh(void) { return wx.have && fig_now() - wx.fetchedAt < EXPIRY_S; }
static float shown(float c) { return fahrenheit ? c * 9 / 5 + 32 : c; }
static void temp_text(char *b, size_t n, float c, bool ok)
{
    if (!ok) { snprintf(b, n, "--°"); return; }
    int v = (int)lroundf(shown(c));
    snprintf(b, n, "%d°", v == 0 ? 0 : v);
}

static int64_t days_from_civil(int y, int m, int d)   // (Howard Hinnant's algorithm, public domain)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
/// "2026-10-17T08:00" in the place's time → UTC seconds.
static int64_t parse_local(const char *s, int offset)
{
    int y, mo, d, h, mi;
    if (sscanf(s, "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5) return 0;
    return days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 - offset;
}

/// The WMO code as an icon and a word (Open-Meteo's table).
static int code_icon(int c, bool day)
{
    if (c == 0) return day ? FIG_ICON_SUNNY : FIG_ICON_CLEAR_NIGHT;
    if (c <= 2) return day ? FIG_ICON_PARTLY_CLOUDY_DAY : FIG_ICON_PARTLY_CLOUDY_NIGHT;
    if (c == 3) return FIG_ICON_CLOUD;
    if (c == 45 || c == 48) return FIG_ICON_FOGGY;
    if (c >= 51 && c <= 57) return FIG_ICON_RAINY_LIGHT;
    if ((c >= 61 && c <= 67) || (c >= 80 && c <= 82)) return FIG_ICON_RAINY;
    if ((c >= 71 && c <= 77) || c == 85 || c == 86) return FIG_ICON_SNOWY;
    if (c >= 95) return FIG_ICON_THUNDERSTORM;
    return FIG_ICON_CLOUD;
}
static const char *code_word(int c)
{
    if (c == 0) return "Clear";
    if (c == 1) return "Mostly clear";
    if (c == 2) return "Partly cloudy";
    if (c == 3) return "Cloudy";
    if (c == 45 || c == 48) return "Fog";
    if (c >= 51 && c <= 57) return "Drizzle";
    if (c >= 61 && c <= 67) return "Rain";
    if (c >= 71 && c <= 77) return "Snow";
    if (c >= 80 && c <= 82) return "Showers";
    if (c == 85 || c == 86) return "Snow showers";
    if (c >= 95) return "Thunderstorm";
    return "Cloudy";
}

static double num(const cJSON *o, const char *k, double def) { const cJSON *v = cJSON_GetObjectItem(o, k); return cJSON_IsNumber(v) ? v->valuedouble : def; }

static void stamp_status(void)
{
    if (!wx.have) return;
    time_t now = time(NULL) + wx.offset;     // the place's clock
    struct tm tm;
    gmtime_r(&now, &tm);
    snprintf(status, sizeof status, "Updated %d:%02d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min);   // as TimeText writes it
}

static void got(const fig_http_result_t *r, void *ctx)
{
    (void)ctx;
    req = -1;
    const cJSON *j = r->json, *cur = j ? cJSON_GetObjectItem(j, "current") : NULL, *hr = j ? cJSON_GetObjectItem(j, "hourly") : NULL;
    const cJSON *dl = j ? cJSON_GetObjectItem(j, "daily") : NULL;
    if (r->status != 200 || !cur || !hr) {
        fails++;
        static const int BACKOFF[] = { 60, 120, 300, 600 };
        nextTry = fig_now() + BACKOFF[fails < 4 ? fails - 1 : 3];
        snprintf(status, sizeof status, "%s", r->error == FIG_ERR_OFFLINE ? "No Wi-Fi" : r->error == FIG_ERR_TIMEOUT ? "It took too long" : r->status ? "The weather service had a problem" : "Can't get the weather");
        ESP_LOGW("weather", "HTTP %d; again in %.0f s", r->status, nextTry - fig_now());
        return;
    }
    fails = 0;
    nextTry = fig_now() + REFRESH_S;
    wx.offset = (int)num(j, "utc_offset_seconds", 0);
    wx.temp = (float)num(cur, "temperature_2m", 0);
    wx.code = (int)num(cur, "weather_code", 3);
    wx.day = num(cur, "is_day", 1) != 0;
    const cJSON *ts = cJSON_GetObjectItem(hr, "time"), *tt = cJSON_GetObjectItem(hr, "temperature_2m");
    const cJSON *tc = cJSON_GetObjectItem(hr, "weather_code"), *td = cJSON_GetObjectItem(hr, "is_day");
    int n = cJSON_GetArraySize(ts);
    wx.n = 0;
    for (int i = 0; i < n && wx.n < HOURS; i++) {
        const cJSON *s = cJSON_GetArrayItem(ts, i), *t = cJSON_GetArrayItem(tt, i);
        if (!cJSON_IsString(s) || !cJSON_IsNumber(t)) continue;
        const cJSON *c = cJSON_GetArrayItem(tc, i), *d = cJSON_GetArrayItem(td, i);
        wx.at[wx.n] = parse_local(s->valuestring, wx.offset);
        wx.t[wx.n] = (float)t->valuedouble;
        wx.c[wx.n] = (uint8_t)(cJSON_IsNumber(c) ? c->valueint : 3);
        wx.d[wx.n] = (uint8_t)(cJSON_IsNumber(d) ? d->valueint != 0 : 1);
        wx.n++;
    }
    const cJSON *mx = dl ? cJSON_GetArrayItem(cJSON_GetObjectItem(dl, "temperature_2m_max"), 0) : NULL;
    const cJSON *mn = dl ? cJSON_GetArrayItem(cJSON_GetObjectItem(dl, "temperature_2m_min"), 0) : NULL;
    wx.hi = cJSON_IsNumber(mx) ? (float)mx->valuedouble : wx.temp;
    wx.lo = cJSON_IsNumber(mn) ? (float)mn->valuedouble : wx.temp;
    fig_place_t p; fig_place_get(&p);
    snprintf(wx.place, sizeof wx.place, "%s", p.name);
    wx.have = true;
    wx.fetchedAt = fig_now();
    stamp_status();
    dataVer++;
    fig_comp_changed("weather.now");
}

static void fetch(void)
{
    if (req >= 0) return;
    fig_place_t p; fig_place_get(&p);
    char url[FIG_HTTP_URL_MAX];
    snprintf(url, sizeof url, "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
             "&current=temperature_2m,weather_code,is_day&hourly=temperature_2m,weather_code,is_day"
             "&daily=temperature_2m_max,temperature_2m_min&forecast_hours=%d&forecast_days=1&timezone=auto", p.lat, p.lon, HOURS);
    req = fig_http_get(url, 15000, got, NULL);
    if (req < 0) nextTry = fig_now() + 60;
    else if (!wx.have) snprintf(status, sizeof status, "Updating");
}

static void on_frame(float dt)
{
    (void)dt;
    int v = fig_place_version();
    if (v != placeVer) {                  // a new place: the old data isn't for it
        if (placeVer >= 0) { wx.have = false; snprintf(status, sizeof status, "Updating"); fig_comp_changed("weather.now"); dataVer++; }
        placeVer = v;
        nextTry = 0;
        if (req >= 0) { fig_http_cancel(req); req = -1; }
    }
    if (req < 0 && fig_now() >= nextTry) {
        if (fig_http_online()) fetch();
        else { nextTry = fig_now() + 10; if (!wx.have) snprintf(status, sizeof status, "No Wi-Fi"); }
    }
    // expiry: the face's slot has valid_until; the screens read fresh() as they draw
    static bool wasFresh;
    if (fresh() != wasFresh) { wasFresh = fresh(); dataVer++; }
}

// ===== drawing: now, and the next hours =====

/// The hours from now on (an hour that has ended drops off).
static int first_hour(void)
{
    int64_t now = (int64_t)time(NULL);
    int i = 0;
    while (i < wx.n - 1 && wx.at[i] + 3600 <= now) i++;
    return i;
}
static int hour_of(int i) { int64_t l = wx.at[i] + wx.offset; return (int)(((l / 3600) % 24 + 24) % 24); }

/// Now: the icon and the temperature side by side, one group centred, its middle at cy.
static void draw_now(const fig_xf_t *f, float a, float cy, const fig_text_style_t *st, float isz)
{
    const fig_theme_t *th = fig_theme();
    char t[8];
    bool ok = fresh();
    temp_text(t, sizeof t, wx.temp, ok);
    float tw = fig_text_width(st, t), gw = isz + FIG_SPACE_S + tw, x = FIG_REF_C - gw / 2;
    fig_icon(f, wx.have ? code_icon(wx.code, wx.day) : FIG_ICON_CLOUD, x + isz / 2, cy, isz, ok ? th->primary : th->outline, a);
    fig_text_mid(st, t, f, x + isz + FIG_SPACE_S + tw / 2, cy, ok ? th->onSurface : th->onSurfaceVariant, a);
}

/// The next hours as columns every three hours (the hour on the place's clock, the icon, the temperature), centred on
/// cx0 + i·pitch, the hour's middle at y.
#define FC_N 3
#define FC_ICON 32.0f                     // the forecast's icons: each column (hour, icon, temperature) is 100 px wide
#define FC_STEP 3
static void draw_forecast(const fig_xf_t *f, float a, float y, float pitch)
{
    const fig_theme_t *th = fig_theme();
    int i0 = first_hour();
    for (int c = 0; c < FC_N; c++) {
        int i = i0 + FC_STEP * (c + 1);
        if (i >= wx.n) break;
        float cx = FIG_REF_C + (c - (FC_N - 1) / 2.0f) * pitch;
        int h = hour_of(i);
        char hb[8], tb[8];
        snprintf(hb, sizeof hb, "%d %s", h % 12 ? h % 12 : 12, h < 12 ? "AM" : "PM");
        temp_text(tb, sizeof tb, wx.t[i], true);
        fig_text_mid(&FIG_TYPE_BODY_SMALL, hb, f, cx, y, th->onSurfaceVariant, a);
        fig_icon(f, code_icon(wx.c[i], wx.d[i]), cx, y + 34, FC_ICON, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, tb, f, cx, y + 70, th->onSurface, a);
    }
}

// ===== the menu: the places; Settings =====

static const fig_screen_t MAIN;
static const fig_menu_t SETTINGS_M;
static int menu_count(void) { return fig_place_count() + (fig_place_index() < 0); }
static void menu_item(int i, fig_menu_item_t *o)
{
    o->icon = FIG_ICON_LOCATION;
    if (i < fig_place_count()) { o->label = fig_place_at(i)->name; o->checked = fig_place_index() == i; }
    else { static fig_place_t p; fig_place_get(&p); o->label = p.name; o->sub = "Set by latitude and longitude"; o->checked = true; }
}
static void menu_pick(int i) { if (i < fig_place_count()) fig_place_set(fig_place_at(i)); }
static const fig_menu_t MENU = { .app = &WEATHER_APP, .title = "Places", .count = menu_count,
                                 .item = menu_item, .pick = menu_pick, .settings_menu = &SETTINGS_M };   // the places, then Settings

// ===== the main screen: one reading, then the next hours =====
// The top bar: the place as a blind button (the pin and the city's name along the rim; its blind lists the places, fit)
// (no clock: not a time app); its blind: the places, then Settings (Fahrenheit, Refresh now, About). The OS draws, presses
// and opens it.

static const fig_top_bar_t *bar_now(void)
{
    static fig_place_t p;
    static fig_top_bar_t b;
    fig_place_get(&p);
    b = (fig_top_bar_t){ .n = 1, .slot = {
        { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_LOCATION, .label = p.name, .menu = &MENU } } };
    return &b;
}
#define LOAD_Y 274.0f                    // the loading indicator's centre, under the title
static void main_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    draw_now(f, a, 150, &FIG_TYPE_NUMERAL_LARGE, 72);       // the icon 72 px, beside the 100 px numeral
    bool ok = fresh();
    char hl[40], h[8], l[8];
    temp_text(h, sizeof h, wx.hi, ok); temp_text(l, sizeof l, wx.lo, ok);
    snprintf(hl, sizeof hl, "H %s  L %s", h, l);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, ok ? code_word(wx.code) : req >= 0 ? "Getting the weather" : wx.have ? "Out of date" : "No data yet",
                 f, FIG_REF_C, 222, ok ? th->onSurface : th->onSurfaceVariant, a);
    if (ok) {
        fig_text_mid(&FIG_TYPE_BODY_MEDIUM, hl, f, FIG_REF_C, 258, th->onSurfaceVariant, a);
        fig_divider(f, a, FIG_REF_C - 130, 287, 260);
        draw_forecast(f, a, 318, 100);
    } else if (req < 0) fig_text_mid(&FIG_TYPE_BODY_MEDIUM, status, f, FIG_REF_C, 258, th->tertiary, a);
}
// while a fetch runs and there's nothing fresh to show: the loading indicator under the words, the screen's moving part
// (only there: the still frame is hashed without it)
static bool loading_now(void) { return req >= 0 && !fresh(); }
static void main_moving(const fig_xf_t *f, float a) { if (loading_now()) fig_loading(f, a, FIG_REF_C, LOAD_Y, FIG_LOADING_S, false); }
static bool main_box(int b[4]) { return loading_now() && fig_loading_box(FIG_REF_C, LOAD_Y, FIG_LOADING_S, b); }
static const fig_screen_t MAIN = { .name = "weather", .app = &WEATHER_APP, .draw = main_draw, .draw_moving = main_moving,
                                   .moving_box = main_box, .top_bar = bar_now };

// ===== Settings, the places' submenu: Fahrenheit, Refresh now, About (a switch in place, an action, a fact) =====

enum { MR_UNIT, MR_REFRESH, MR_ABOUT, MR_N };
static char refreshSub[48];
static int more_count(void) { return MR_N; }
static void more_item(int i, fig_menu_item_t *o)
{
    if (i == MR_UNIT) { o->kind = FIG_MENU_SWITCH; o->label = "Fahrenheit"; o->on = fahrenheit; }
    else if (i == MR_REFRESH) {
        snprintf(refreshSub, sizeof refreshSub, "%s", req >= 0 ? "Updating" : status);
        o->kind = FIG_MENU_ACTION; o->icon = FIG_ICON_REFRESH; o->label = "Refresh now"; o->sub = refreshSub;
    } else { o->kind = FIG_MENU_INFO; o->icon = -1; o->label = "Open-Meteo"; o->sub = "CC BY 4.0"; }
}
static void more_pick(int i)
{
    if (i == MR_UNIT) { fahrenheit = !fahrenheit; fig_settings_set(&WEATHER_APP, "wx.unit", fahrenheit ? "f" : "c"); fig_comp_changed("weather.now"); }
    else if (i == MR_REFRESH && req < 0) { fails = 0; nextTry = 0; }
}
static const fig_menu_t SETTINGS_M = { .app = &WEATHER_APP, .title = "Settings", .count = more_count,
                                 .item = more_item, .pick = more_pick };

// ===== the face: weather.now; the tile =====

static bool now_get(fig_comp_type_t type, fig_comp_data_t *d)
{
    d->icon = wx.have ? code_icon(wx.code, wx.day) : FIG_ICON_CLOUD;
    if (!wx.have) return false;                                 // "--" with the icon
    temp_text(d->text, sizeof d->text, wx.temp, true);
    snprintf(d->long_text, sizeof d->long_text, "%s %s, %s", d->text, code_word(wx.code), wx.place);
    snprintf(d->desc, sizeof d->desc, "%s %s", d->text, code_word(wx.code));
    d->valid_until = wx.fetchedAt + EXPIRY_S;                   // past it the face shows "--", never an old value
    (void)type;
    return true;
}
static const fig_comp_provider_t WX_NOW = { .id = "weather.now", .name = "Now",
    .types = FIG_COMP_T(FIG_COMP_SHORT_TEXT) | FIG_COMP_T(FIG_COMP_LONG_TEXT), .get = now_get };
static const fig_comp_provider_t *const WX_COMPS[] = { &WX_NOW, NULL };

static void tile_draw(const fig_xf_t *f, float a)
{
    const fig_theme_t *th = fig_theme();
    draw_now(f, a, 180, &FIG_TYPE_NUMERAL_MEDIUM, 60);      // the icon 60 px, beside the 80 px numeral
    bool ok = fresh();
    char hl[48], h[8], l[8];
    temp_text(h, sizeof h, wx.hi, ok); temp_text(l, sizeof l, wx.lo, ok);
    snprintf(hl, sizeof hl, "H %s  L %s", h, l);
    fig_text_mid(&FIG_TYPE_TITLE_SMALL, ok ? code_word(wx.code) : status, f, FIG_REF_C, 250, th->onSurface, a);
    if (ok) fig_text_mid(&FIG_TYPE_BODY_MEDIUM, hl, f, FIG_REF_C, 286, th->onSurfaceVariant, a);
}
static void tile_tap(float x, float y) { fig_sfx(FIG_SFX_CLICK); fig_nav_open_from(FIG_REF_C, FIG_REF_C, 120); fig_nav_push(&MAIN, FIG_ENTER_PUSH); }
static const fig_tile_t TILE = { .draw = tile_draw, .tap = tile_tap };

// ===== the app =====

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
    if (!fresh() && req < 0) nextTry = 0;          // opened with old data: try now
}
// the console (a developer's aid): weather refresh; weather age SECONDS (pretend the data is that old)
static void cmd(const char *a, const char *rest)
{
    char buf[48], w[12] = "";
    int n = 0;
    snprintf(buf, sizeof buf, "%s %s", a ? a : "", rest ? rest : "");
    sscanf(buf, "%11s %d", w, &n);
    if (!strcmp(w, "refresh")) { fails = 0; nextTry = 0; }
    else if (!strcmp(w, "age") && wx.have) { wx.fetchedAt = fig_now() - n; nextTry = fig_now() + 3600; fig_comp_changed("weather.now"); }
}
static void on_start(void)
{
    char u[4];
    fahrenheit = fig_settings_get(&WEATHER_APP, "wx.unit", u, sizeof u) && u[0] == 'f';
    fig_console_add("weather", cmd);
}

extern const fig_app_icon_t WEATHER_ICON;      // weather_icon.c (tools/gen-app-icons.py, design/round-shell/icons/weather.svg)
const fig_app_t WEATHER_APP = { .icon_image = &WEATHER_ICON,
    .id = "weather", .name = "Weather", .icon = FIG_ICON_PARTLY_CLOUDY_DAY, .seed = 0x9BC2E5,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .tile = &TILE, .complications = WX_COMPS,
};
