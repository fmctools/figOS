// Weather as an installable app (id "forecast": "weather" is the reference app's here, and another package's in the
// store): now, the next hours and the next days. The forecast is FMC Companion's `weather` (its docs/miniapp-rpc.md),
// asked when the app opens and every 15 minutes while it shows; the place's name is its `location`. The last answer is
// kept: past an hour "now" is the forecast's own entry for this hour, with its age beside it; past 12 hours, "--".
// Without Companion: the temperature and the city the watch itself has from its phone (fig_weather_get).
// The units: "temp" (c, f) and "wind" (ms, kmh, mph) in the app's storage on the phone, set on its settings page there
// (settings.html) or in the watch's blind, which sends them.
// ponytail: a unit changed on the watch away from the phone wins over one changed there meanwhile.
// ponytail: nothing is asked in the background (figOS lets only the app in front ask).
#include "../util.h"

FIG_APP("forecast", "Weather", "9BC2E5", "sunny");
FIG_ICON("forecast.icon");

#define HOURS 24                                                // weather's most
#define DAYS 7
#define NONE (-999)                                             // a temperature not given (as FIG_W_*'s)
#define FRESH 60                                                // minutes: the reading is "now" so long
#define DEAD (12 * 60)                                          // and past this nothing of it is shown
#define REFRESH 900                                             // s
#define MAGIC 0x33545846
typedef struct { int8_t lo, hi; uint8_t code, rain; } day_t;
typedef struct {
    int32_t magic, at, hour, day;                               // at: the minute it was read, hour: h[0]'s, day: d[0]'s (since 1970, local)
    int16_t temp;                                               // 0.1 degrees C
    uint8_t code, wind, humidity, nh, days;                     // wind: m/s, days: a bit each that came
    struct { int8_t temp; uint8_t code, rain; } h[HOURS];       // rain: %, bit 7: night
    day_t d[DAYS];
    char place[65];
} wx_t;
static wx_t C, got;                                             // the last answer, and the one that's coming
static uint32_t have;                                           // its records so far

enum { WAITING, OK, ASK, DENIED, UNAVAILABLE, SILENT };
static int status, today, minute, lastMin = -1;                 // today: days since 1970
static int nowm(void) { return today * 1440 + minute; }

// what to ask the phone, in this order, one at a time
enum { PUT_TEMP, PUT_WIND, WEATHER, GET_TEMP, GET_WIND, PLACE };
static int todo, asked, plain;                                  // bits; the one asked; plain: a Companion that knows no hours
static uint8_t id;
static double nextAsk, wait_s, askedAt, due;                    // askedAt: the first ask without an answer (0: none)

static int fahrenheit, wind, unsent;                            // the units; unsent: PUT_* bits
static const char *const WIND[] = { "m/s", "km/h", "mph" }, *const WIND_KEY[] = { "ms", "kmh", "mph" };

// ----- the time -----
static int days_of(int y, int m, int d)                         // (H. Hinnant's days_from_civil)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * ((m + 9) % 12) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static int own_t = NONE, own_lo = NONE, own_hi = NONE;          // the watch's own forecast: this hour's, today's
static void clock_read(void)
{
    int t = fig_date(), s = fig_clock(), w[FIG_WEATHER_INTS], k;
    today = t ? days_of(t / 10000, t / 100 % 100, t % 100) : 0;
    minute = s < 0 ? 0 : s / 60;
    own_t = own_lo = own_hi = NONE;
    if (s < 0 || fig_weather_get(w, sizeof w) != FIG_OK) return;
    k = minute / 60 - (w[FIG_W_FIRST_HOUR] + 23) % 24;          // hours since it came (the system drops it at midnight)
    if (k < 0 || k > 24) return;
    own_t = k ? w[FIG_W_HOURS_AT + 2 * (k - 1)] : w[FIG_W_TEMP];
    own_lo = w[FIG_W_DAYS_AT]; own_hi = w[FIG_W_DAYS_AT + 1];
}

// ----- what's true now -----
static int age(void) { return C.magic ? nowm() - C.at : NONE; }   // minutes
static int alive(void) { return age() >= -60 && age() <= DEAD; }  // (before it was read: the clock was set back)
static int this_hour(void) { int i = nowm() / 60 - C.hour; return alive() && i >= 0 && i < C.nh ? i : -1; }
enum { NOTHING, READING, FORECAST, WATCH };
typedef struct { int from, temp, code, night, lo, hi; } now_t;  // temp: 0.1 degrees C, lo, hi: degrees C or NONE; code -1: not known
static now_t now(void)
{
    int h = this_hour(), d = today - C.day;
    now_t n = { NOTHING, NONE, -1, h >= 0 && C.h[h].rain >> 7, NONE, NONE };
    if (alive() && d >= 0 && d < DAYS && C.days >> d & 1) { n.lo = C.d[d].lo; n.hi = C.d[d].hi; }
    if (alive() && age() <= FRESH && C.temp != NONE) { n.from = READING; n.temp = C.temp; n.code = C.code; }
    else if (h >= 0) { n.from = FORECAST; n.temp = C.h[h].temp * 10; n.code = C.h[h].code; }
    else if (own_t != NONE) { n = (now_t){ WATCH, own_t * 10, -1, 0, own_lo, own_hi }; }
    return n;
}

// ----- the words -----
static int put_temp(char *b, int n, int t10)                    // "21°", rounded half away from zero
{
    int v = fahrenheit ? t10 * 18 + 3200 : t10 * 10;
    return put(b, putn(b, n, (v + (v < 0 ? -50 : 50)) / 100), "\u00B0");
}
static int put_hour(char *b, int h)                             // "3PM", "15"
{
    if (fig_clock_24h()) return putn(b, 0, h);
    return put(b, putn(b, 0, h % 12 ? h % 12 : 12), h < 12 ? "AM" : "PM");
}
static int put_ago(char *b, int n, int m)
{
    if (m < 1) return put(b, n, "just now");
    if (m < 60) return put(b, putn(b, n, m), " min ago");
    if (m < 1440) return put(b, putn(b, n, m / 60), " h ago");
    return m < 2880 ? put(b, n, "a day ago") : put(b, putn(b, n, m / 1440), " days ago");
}
static int put_wind(char *b, int n, int ms)
{
    n = putn(b, n, wind == 1 ? (ms * 36 + 5) / 10 : wind == 2 ? (ms * 2237 + 500) / 1000 : ms);
    return put(b, put(b, n, " "), WIND[wind]);
}
static int cut(const char *s, int n, int most) { if (n > most) for (n = most; n && (s[n] & 0xC0) == 0x80; ) n--; return n; }   // at a character

enum { CLEAR, PARTLY, CLOUD, FOG, DRIZZLE, RAIN, SNOW, STORM };
static int sky(int c)                                           // a WMO code's picture
{
    if (c <= 0) return CLEAR;
    if (c <= 2) return PARTLY;
    if (c == 45 || c == 48) return FOG;
    if (c >= 51 && c <= 57) return DRIZZLE;
    if ((c >= 61 && c <= 67) || (c >= 80 && c <= 82)) return RAIN;
    if ((c >= 71 && c <= 77) || c == 85 || c == 86) return SNOW;
    return c >= 95 ? STORM : CLOUD;
}
static const char *word(int c)
{
    static const char *const W[] = { "Clear", "Partly cloudy", "Cloudy", "Fog", "Drizzle", "Rain", "Snow", "Thunderstorm" };
    return c == 1 ? "Mostly clear" : c >= 80 && c <= 82 ? "Showers" : c == 85 || c == 86 ? "Snow showers" : W[sky(c)];
}

/// What stands between the user and the forecast, in two lines; NULL: nothing.
static const char *trouble(const char **more)
{
    static const char *const T[][2] = {
        [WAITING] = { "Asking your phone", "" },
        [ASK] = { "Allow Weather", "Answer FMC Companion on your phone." },
        [DENIED] = { "No access", "Turn on Weather in FMC Companion on your phone." },
        [UNAVAILABLE] = { "No forecast", "The phone can\u2019t get the weather now." },
        [SILENT] = { "No answer", "Open FMC Companion on your phone." },
    };
    if (status == OK) return NULL;
    *more = T[status][1];
    return T[status][0];
}

// ----- the rows -----
enum { R_NOW, R_NOTE, R_HOURS, R_DETAILS, R_DAY };
#define COLS 5
#define NOTE_W 272.0f                                           // a header row's 320 less the padding
#define MAX_ROWS (5 + DAYS)
static struct { int8_t kind, i; } rows[MAX_ROWS];
static int nrows, wasH[MAX_ROWS], nwas = -1;                    // the heights the list has (-1: from its top)

static int rainy(int i) { int r = 0; for (int k = i; k < i + COLS; k++) r |= (C.h[k].rain & 127) >= 10; return r; }
static int put_note(char *b) { const char *more = "", *s = trouble(&more); return s ? put(b, put(b, put(b, 0, s), ". "), more) : 0; }
static void add(int *h, int kind, int i, int height) { h[nrows] = height; rows[nrows].kind = (int8_t)kind; rows[nrows++].i = (int8_t)i; }

/// Where it is. The top bar's button takes 15 bytes, and its curved letters are Latin-1 only (no "Москва"): any other
/// name stands over the temperature, and the button says "Weather".
static int put_place(char *b, int from) { int n = from == WATCH ? fig_weather_city(b, 65) : put(b, 0, C.place); return n < 0 ? 0 : cut(b, n, 64); }
static int fits(const char *b, int n) { for (int i = 0; i < n; i++) if ((uint8_t)b[i] > 0xC3) return 0; return n && n <= 15; }

static void build(void)
{
    int h[MAX_ROWS], from = now().from, i = this_hour() + 1;
    char b[160];
    int n = put_place(b, from), f = fits(b, n);
    fig_top_bar(f ? b : "Weather", f ? n : 7, 0, 0);
    nrows = 0;
    if (from) {
        add(h, R_NOW, 0, !n || f ? -172 : -184);
        if (i) for (int k = 0; k < 2 && i + COLS <= C.nh; k++, i += COLS) add(h, R_HOURS, i, rainy(i) ? 156 : 132);
        if (status != OK && status != WAITING) add(h, R_NOTE, 0, -(int)(fig_text_box(FIG_T_BODY_SMALL, b, put_note(b), 0, 0, NOTE_W, 4, FIG_ALIGN_CENTER, 0, 1) + 24));
        if (from == READING) add(h, R_DETAILS, 0, 116);
        for (int d = today - C.day; alive() && d < DAYS; d++) if (d >= 0 && C.days >> d & 1) add(h, R_DAY, d, 88);
    }
    fig_edge_button("Ask again", !nrows && status != WAITING ? 9 : 0, 0);
    if (nrows == nwas && !memcmp(h, wasH, sizeof *h * (size_t)nrows)) return;
    fig_list(h, nrows * 4, nwas < 0 ? 0 : -1);
    memcpy(wasH, h, sizeof h); nwas = nrows;
}
// ----- the faces: the temperature between today's low and high -----
static int face_text(char *b) { now_t n = now(); return n.from ? put_temp(b, 0, n.temp) : put(b, 0, "--"); }
FIG_EXPORT(face) void face(void)
{
    now_t n = now();
    char b[12];
    float v = n.temp / 10.0f, lo = 0, hi = 1;
    if (n.from && n.lo != NONE && n.hi != NONE) { lo = fminf(n.lo, v); hi = fmaxf(n.hi, v); } else v = 0;
    fig_face_value(v, lo, hi, 0, n.code >= 0 && sky(n.code) == CLEAR && !n.night ? FIG_I_SUNNY : 0, b, face_text(b));
}
static double tick;
FIG_EXPORT(frame) void frame(float dt)                          // once a second: the clock, and a value the hour changed
{
    static char was[12];
    static int nw;
    char b[12];
    (void)dt;
    if (fig_now() < tick) return;
    tick = fig_now() + 1;
    clock_read();
    int n = face_text(b);
    if (n == nw && !memcmp(b, was, (size_t)n)) return;
    memcpy(was, b, (size_t)n); nw = n;
    fig_face_changed();
}

// ----- the phone -----
static void ask(void)
{
    static const char *const KEY[] = { [PUT_TEMP] = "temp", [PUT_WIND] = "wind", [GET_TEMP] = "temp", [GET_WIND] = "wind" };
    double t = fig_now();
    uint8_t m[24] = { 'R', '1', 'Q' };
    int n = 5, s = 0;
    while (!(todo >> s & 1)) s++;
    if (s != asked) askedAt = 0;
    asked = s;
    if (!++id) id = 1;
    m[3] = id;
    if (s == WEATHER) { m[4] = 0x30; m[n++] = DAYS; if (!plain) m[n++] = HOURS; }
    else if (s == PLACE) m[4] = 0x20;
    else {
        const char *v = s == PUT_TEMP ? fahrenheit ? "f" : "c" : WIND_KEY[wind];
        m[4] = s < WEATHER ? 0x61 : 0x60;
        if (s < WEATHER) { m[n++] = 0; m[n++] = 1; m[n++] = 4; }   // part 0 of 1; the key's length
        n = put((char *)m, n, KEY[s]);
        if (s < WEATHER) n = put((char *)m, n, v);
    }
    int r = fig_phone_send(m, n);
    if (r == FIG_ERR_BUSY) { nextAsk = t + 0.5; return; }
    have = 0;
    memset(&got, 0, sizeof got);
    got.temp = NONE;
    if (!askedAt) askedAt = t;
    nextAsk = t + wait_s;                                       // no answer by then: again, half as often each time
    wait_s = wait_s >= 150 ? 300 : wait_s * 2;
    if (r != FIG_OK && todo >> WEATHER & 1 && status != SILENT) { status = SILENT; build(); }
}
static void ask_for(int what) { todo |= what; wait_s = 3; askedAt = nextAsk = 0; }

static void record(int i, const uint8_t *r, int n)              // one of the open answer's
{
    if (asked == WEATHER && r[0] == 0 && n >= 7) {
        got.temp = (int16_t)(r[1] | r[2] << 8); got.code = r[3]; got.wind = r[4]; got.humidity = r[5];
        got.at = nowm() - r[6];
    } else if (asked == WEATHER && r[0] == 2 && n >= 2) {
        int off = (r[1] - minute / 60 + 24) % 24;               // its first hour: this one, or a later one
        got.hour = nowm() / 60 + (off == 23 ? -1 : off);        // (the phone's clock a little behind: the one before)
        got.nh = (uint8_t)((n - 2) / 3 > HOURS ? HOURS : (n - 2) / 3);
        memcpy(got.h, r + 2, (size_t)got.nh * 3);
    } else if (asked == WEATHER && r[0] == 1 && n >= 6 && r[1] < DAYS) {
        got.d[r[1]] = (day_t){ (int8_t)r[2], (int8_t)r[3], r[4], r[5] };
        got.days |= (uint8_t)(1 << r[1]);
    } else if (asked == PLACE && n >= 6) {                      // (where it is, r[0] to r[3], isn't kept)
        n = cut((const char *)r + 6, n - 6, 64);
        for (int k = 0; k < n; k++) got.place[k] = r[6 + k] < ' ' ? ' ' : (char)r[6 + k];
    } else if (i == 1) memcpy(got.place, r, (size_t)(n > 8 ? 8 : n));   // a setting's text
}
static void keep(void) { fig_store_put(FIG_S("wx"), &C, sizeof C); }
static void answered(int st, int total)                         // the whole of it
{
    char was[65];
    todo &= ~(1 << asked);
    askedAt = nextAsk = 0; wait_s = 3;
    if (asked == WEATHER) {
        due = fig_now() + REFRESH;
        if (!st && (got.temp != NONE || got.nh || got.days)) {   // (nothing in it: what it has stays)
            if (got.temp == NONE) got.at = nowm();
            got.magic = MAGIC; got.day = today;
            memcpy(got.place, C.place, sizeof got.place);
            C = got;
            keep();
            status = OK;
            todo |= 1 << PLACE;
        } else if (st == 1 && !plain) { plain = 1; todo |= 1 << WEATHER; return; }
        else { status = st == 4 ? ASK : st == 2 ? DENIED : UNAVAILABLE; due = fig_now() + (st == 4 ? 10 : 300); }
        tick = 0;                                               // (the faces' value)
    } else if (asked == PLACE) {                                // refused: no name; no fix now: the one it had
        if (st == 3) return;
        memcpy(was, C.place, sizeof was);
        memcpy(C.place, got.place, sizeof C.place);
        if (memcmp(was, C.place, sizeof was)) keep();
    } else if (asked < WEATHER) { unsent &= ~(1 << asked); save_int("unsent", unsent); }
    else if (!st && total > 1) {                                // (nothing set there: what the watch has)
        if (asked == GET_TEMP) save_int("temp", fahrenheit = got.place[0] == 'f');
        else for (int i = 0; i < 3; i++) if (!strcmp(got.place, WIND_KEY[i])) save_int("wind", wind = i);
        tick = 0;
    }
    build();
}
static void take(const uint8_t *m, int n)                       // "R1A" id status index total record, or "R1C"
{
    if (n == 3 && m[2] == 'C') { ask_for(1 << GET_TEMP | 1 << GET_WIND | (status != OK) << WEATHER); return; }
    if (n < 7 || m[3] != id || !askedAt) return;
    int i = m[5], total = m[4] ? 0 : m[6];
    if (total) {
        if (total > 31 || i >= total || have >> i & 1) return;
        if (n > 7) record(i, m + 7, n - 7);
        have |= 1u << i;
        if (have != (1u << total) - 1) return;
    }
    answered(m[4], total);
}

FIG_EXPORT(start) void start(void)
{
    fahrenheit = load_int("temp", 0, 0, 1);
    wind = load_int("wind", 0, 0, 2);
    unsent = load_int("unsent", 0, 0, 3);
    if (fig_store_get(FIG_S("wx"), &C, sizeof C) != sizeof C || C.magic != MAGIC || C.nh > HOURS) memset(&C, 0, sizeof C);
    C.place[64] = 0;
}
FIG_EXPORT(enter) void enter(void)
{
    clock_read();
    status = WAITING;
    due = 1e18;
    todo = 0;
    ask_for(unsent | 1 << WEATHER | 1 << GET_TEMP | 1 << GET_WIND);
    nwas = -1;
    build();
}
FIG_EXPORT(step) void step(float dt)
{
    uint8_t m[FIG_PHONE_MSG];
    (void)dt;
    for (int k = 0, n; k < 4 && (n = fig_phone_recv(m, sizeof m)) > 0; k++) take(m, n);
    double t = fig_now();
    if (t >= due) { due = 1e18; ask_for(1 << WEATHER); }
    if (todo && t >= nextAsk) ask();
    if (askedAt && t - askedAt > 8 && todo >> WEATHER & 1 && status != SILENT) { status = SILENT; build(); }
    if (minute != lastMin) { lastMin = minute; build(); }
}

// ----- drawing -----
static void cloud(float x, float y, float k, int c)             // some 80 k wide, its middle at (x, y)
{
    fig_fill_rrect(x - 40 * k, y - 4 * k, 80 * k, 30 * k, 15 * k, c, 1);
    fig_fill_circle(x - 9 * k, y - 6 * k, 22 * k, c, 1);
    fig_fill_circle(x + 17 * k, y, 16 * k, c, 1);
}
static void moon(float x, float y, float k, int bg)
{
    fig_fill_circle(x, y, 34 * k, FIG_C_WARNING, 1);
    fig_fill_circle(x + 17 * k, y - 13 * k, 28 * k, bg, 1);
}
/// A WMO code's picture s across, over bg.
static void picture(int code, int night, float x, float y, float s, int bg)
{
    float k = s / 100;
    int w = sky(code);
    if (w == CLEAR) { if (night) moon(x, y, k * 1.1f, bg); else fig_icon(FIG_I_SUNNY, x, y, s * 1.1f, FIG_C_WARNING, 1); return; }
    if (w == PARTLY) {
        if (night) moon(x + 18 * k, y - 16 * k, k * 0.8f, bg); else fig_icon(FIG_I_SUNNY, x + 18 * k, y - 16 * k, s * 0.78f, FIG_C_WARNING, 1);
        cloud(x - 6 * k, y + 14 * k, k * 1.14f, bg);            // (a gap round the cloud)
        cloud(x - 6 * k, y + 14 * k, k, FIG_C_ON_SURFACE);
        return;
    }
    cloud(x, y + (w == CLOUD ? 0 : -14 * k), k * 1.1f, w == CLOUD ? FIG_C_ON_SURFACE : FIG_C_ON_SURFACE_VARIANT);
    if (w == FOG) for (int i = 0; i < 2; i++) fig_line(x - (34 - 10 * i) * k, y + (26 + 15 * i) * k, x + (34 - 10 * i) * k, y + (26 + 15 * i) * k, 7 * k, FIG_C_ON_SURFACE_VARIANT, 1);
    if (w == STORM) fig_icon(FIG_I_BOLT, x, y + 26 * k, s * 0.56f, FIG_C_WARNING, 1);
    if (w == DRIZZLE || w == RAIN) for (int i = -1; i < 2; i++) {
        float d = w == RAIN ? 20 : 9, cx = x + 22 * i * k;
        fig_line(cx + d / 6 * k, y + 25 * k, cx - d / 4 * k, y + (25 + d) * k, 8 * k, FIG_C_PRIMARY, 1);
    }
    if (w == SNOW) for (int i = -1; i < 2; i++) fig_fill_circle(x + 22 * i * k, y + (i ? 27 : 38) * k, 6 * k, FIG_C_PRIMARY, 1);
}
static void mid(int type, const char *b, int n, float x, float y, int color) { fig_text(type, b, n, x, y, FIG_ALIGN_MIDDLE, color, 1); }
static int put_range(char *b, const now_t *n)
{
    if (n->lo == NONE || n->hi == NONE) return 0;
    return put_temp(b, put(b, put_temp(b, put(b, 0, "H "), n->hi * 10), "  L "), n->lo * 10);
}

FIG_EXPORT(draw) void draw(void)                                // (the rows are the OS's list's to draw)
{
    if (nrows) return;
    char b[48];
    const char *more = "", *s = trouble(&more);
    float y = C.magic ? 118 : status == WAITING ? 184 : 134;
    if (C.magic) mid(FIG_T_NUMERAL_LARGE, "--\u00B0", 4, 233, y, FIG_C_ON_SURFACE_VARIANT);
    else picture(2, 0, 233, y, 120, FIG_C_BACKGROUND);
    if (!s) s = "No forecast";                                  // (an answer with nothing of now in it)
    fig_text(FIG_T_TITLE_LARGE, s, LEN(s), 233, y + 86, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    float h = more[0] ? fig_text_box(FIG_T_BODY_MEDIUM, more, LEN(more), 53, y + 110, 360, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1) : 0;
    if (C.magic && age() > 0) mid(FIG_T_BODY_SMALL, b, put_ago(b, put(b, 0, "Last forecast "), age()), 233, y + 130 + h, FIG_C_ON_SURFACE_VARIANT);
}

FIG_EXPORT(list_row) void list_row(int i, float w, float h, float r, int pressed)
{
    (void)pressed;                                              // (nothing to open)
    if (i < 0 || i >= nrows) return;
    char b[160];
    int n, k = rows[i].i;
    if (rows[i].kind == R_NOW) {
        now_t N = now();
        float y = 58;
        if ((n = put_place(b, N.from)) && !fits(b, n)) { fig_text_box(FIG_T_BODY_SMALL, b, n, 6, -6, w - 12, 1, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1); y = 70; }
        n = put_temp(b, 0, N.temp);
        float tw = fig_text_width(FIG_T_NUMERAL_LARGE, b, n), s = N.code < 0 ? 0 : 92, x = (w - tw - (s ? s + 16 : 0)) / 2;
        if (s) picture(N.code, N.night, x + s / 2, y, s, FIG_C_BACKGROUND);
        mid(FIG_T_NUMERAL_LARGE, b, n, x + (s ? s + 16 : 0) + tw / 2, y, FIG_C_ON_SURFACE);
        n = N.code < 0 ? put_range(b, &N) : put(b, 0, word(N.code));
        mid(FIG_T_TITLE_SMALL, b, n, w / 2, y + 64, FIG_C_ON_SURFACE);
        n = N.from == READING ? put_range(b, &N) : N.from == WATCH ? put(b, 0, "From the watch") : put_ago(b, put(b, 0, "Updated "), age());
        mid(FIG_T_BODY_MEDIUM, b, n, w / 2, y + 95, N.from == READING ? FIG_C_ON_SURFACE_VARIANT : FIG_C_TERTIARY);
        return;
    }
    if (rows[i].kind == R_NOTE) {
        fig_text_box(FIG_T_BODY_SMALL, b, put_note(b), (w - NOTE_W) / 2, 8, NOTE_W, 4, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        return;
    }
    fig_fill_rrect(0, 0, w, h, r, FIG_C_SURFACE_CONTAINER, 1);
    if (rows[i].kind == R_HOURS) {
        for (int c = 0; c < COLS && k + c < C.nh; c++) {
            float x = w / 2 + (c - (COLS - 1) / 2.0f) * (fig_clock_24h() ? 72 : 75);
            int rain = C.h[k + c].rain & 127;
            mid(FIG_T_BODY_SMALL, b, put_hour(b, (C.hour + k + c) % 24), x, 26, FIG_C_ON_SURFACE_VARIANT);
            picture(C.h[k + c].code, C.h[k + c].rain >> 7, x, 64, 44, FIG_C_SURFACE_CONTAINER);
            mid(FIG_T_LABEL_MEDIUM, b, put_temp(b, 0, C.h[k + c].temp * 10), x, 104, FIG_C_ON_SURFACE);
            if (rain >= 10) mid(FIG_T_BODY_SMALL, b, put(b, putn(b, 0, rain), "%"), x, 131, FIG_C_PRIMARY);
        }
        return;
    }
    if (rows[i].kind == R_DETAILS) {
        int now_h = this_hour(), cols = now_h < 0 ? 2 : 3;
        for (int c = 0; c < cols; c++) {
            static const char *const NAME[] = { "Wind", "Humidity", "Rain" };
            float x = w / 2 + (c - (cols - 1) / 2.0f) * 122;
            n = c == 0 ? put_wind(b, 0, C.wind) : put(b, putn(b, 0, c == 1 ? C.humidity : C.h[now_h].rain & 127), "%");
            mid(FIG_T_BODY_SMALL, NAME[c], LEN(NAME[c]), x, 38, FIG_C_ON_SURFACE_VARIANT);
            mid(FIG_T_LABEL_MEDIUM, b, n, x, 74, FIG_C_ON_SURFACE);
        }
        return;
    }
    static const char DAY[] = "MonTueWedThuFriSatSun";          // a day: its name, the picture, the rain, low and high
    const day_t *d = &C.d[k];
    float y = h / 2;
    if (C.day + k == today) fig_text(FIG_T_LABEL_MEDIUM, "Today", 5, 28, y - 17, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
    else fig_text(FIG_T_LABEL_MEDIUM, DAY + 3 * ((C.day + k + 3) % 7), 3, 28, y - 17, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
    picture(d->code, 0, 157, y, 48, FIG_C_SURFACE_CONTAINER);
    if (d->rain >= 10) mid(FIG_T_BODY_SMALL, b, put(b, putn(b, 0, d->rain), "%"), 217, y, FIG_C_PRIMARY);
    fig_text(FIG_T_LABEL_MEDIUM, b, put_temp(b, 0, d->lo * 10), 312, y - 17, FIG_ALIGN_RIGHT, FIG_C_ON_SURFACE_VARIANT, 1);
    fig_text(FIG_T_LABEL_MEDIUM, b, put_temp(b, 0, d->hi * 10), 386, y - 17, FIG_ALIGN_RIGHT, FIG_C_ON_SURFACE, 1);
}

// ----- the hand -----
FIG_EXPORT(edge_tap) void edge_tap(void) { status = WAITING; ask_for(1 << WEATHER); build(); }

FIG_EXPORT(menu_count) int menu_count(int m) { return m > 1 ? 0 : 3; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    char b[40];
    int n = 0;
    if (m) { fig_menu_row(WIND[i], LEN(WIND[i]), FIG_S(""), 0); return FIG_ROW_CHOICE | (wind == i ? FIG_ROW_ON : 0); }
    if (i == 0) { fig_menu_row(FIG_S("Fahrenheit"), FIG_S(""), 0); return FIG_ROW_SWITCH | (fahrenheit ? FIG_ROW_ON : 0); }
    if (i == 1) { fig_menu_row(FIG_S("Wind"), WIND[wind], LEN(WIND[wind]), 0); return FIG_ROW_OPENS(1); }
    if (askedAt && asked == WEATHER) n = put(b, 0, "Asking your phone");
    else if (C.magic) n = put_ago(b, put(b, 0, "Updated "), age());
    fig_menu_row(FIG_S("Refresh"), b, n, FIG_I_REFRESH);
    return FIG_ROW_ACTION | FIG_ROW_APART;
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    if (!m && i == 2) { ask_for(1 << WEATHER); return; }
    int put = m ? 1 << PUT_WIND : 1 << PUT_TEMP;
    if (m) save_int("wind", wind = i); else save_int("temp", fahrenheit = !fahrenheit);
    save_int("unsent", unsent |= put);
    ask_for(put);
    tick = 0;
}
