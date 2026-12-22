// Calendar as an installable app (id "agenda"): the next seven days' events from the phone's calendar, by day, and a
// month with a dot on the days that have any. The events are FMC Companion's calendar.events (its docs/miniapp-rpc.md),
// asked when the app opens and every five minutes while it shows; the last answer is kept and shown at once.
// How many days: "days" in the app's storage on the phone, from its settings page there (settings.html).
// ponytail: nothing is asked in the background.
#include "../util.h"

FIG_APP("agenda", "Calendar", "FA674F", "list");
FIG_ICON("agenda.icon");

#define DAYS 7                                                  // calendar.events' most
#define MAX_EV 20                                               // calendar.events' most
#define TITLE 64
enum { ALL_DAY = 1, TENTATIVE = 2, HIDDEN = 4 };                // an event's flags
typedef struct { int8_t day; uint8_t flags, len, h; uint16_t start, dur, color; char title[TITLE]; } ev_t;   // h: the title's height, color: RGB565
#define MAGIC 0x32414746
static struct { int32_t magic, day, minute, n; ev_t e[MAX_EV]; } C;   // the last answer: the day (since 1970) and minute it came
static ev_t got[MAX_EV];                                        // the open answer's records, by index
static uint32_t have;                                           // and which came

enum { WAITING, OK, ASK, DENIED, UNAVAILABLE, SILENT };
static int status, today, minute, lastMin = -1;                 // today: days since 1970
static uint8_t id;
static int days = DAYS, readDays;                               // the setting; to be read from the phone before the events
static double nextAsk, wait_s, askedAt;                         // askedAt: the first ask without an answer (0: none)

enum { R_EVENT, R_DAY, R_NOTE };
enum { NOW = 1, NEXT };
typedef struct { int8_t kind, ev, day, mark; } row_t;          // mark: the event that's on, or the next one today
static row_t rows[2 * MAX_EV + 2];
static int nrows, busy;                                         // busy: a bit a day from today that has an event
static int month, off;                                          // the month view, off months from this one
static spring_t slide;                                          // its page, px

// ----- dates (days since 1970-01-01, a Thursday) -----
static int days_of(int y, int m, int d)                         // (H. Hinnant's days_from_civil)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * ((m + 9) % 12) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static int month_days(int y, int m) { return m == 2 ? 28 + ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) : 30 + ((m + m / 8) & 1); }
static int weekday(int day) { return (day + 3) % 7; }           // 0: Monday
static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec", DAY[] = "MonTueWedThuFriSatSun";
static const char *const MONTH[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                     "September", "October", "November", "December" };
static int put3(char *b, int n, const char *names, int i) { memcpy(b + n, names + 3 * i, 3); return n + 3; }

static int put_clock(char *b, int n, int m, int half)           // half: with AM or PM (a 12-hour clock's)
{
    int h = m / 60 % 24;
    if (fig_clock_24h()) return put2(b, put(b, put2(b, n, h), ":"), m % 60);
    n = put2(b, put(b, putn(b, n, h % 12 ? h % 12 : 12), ":"), m % 60);
    return half ? put(b, n, h < 12 ? " AM" : " PM") : n;
}
static int put_time(char *b, int n, int m) { return put_clock(b, n, m, 1); }
static int put_min(char *b, int n, int m)                       // "25 min", "2 h", "1 h 30 min"
{
    if (m >= 60) { n = put(b, putn(b, n, m / 60), " h"); if (!(m %= 60)) return n; n = put(b, n, " "); }
    return put(b, putn(b, n, m), " min");
}
static int put_date(char *b, int k)                             // "24 Dec", k days from today
{
    int t = fig_date(), y = t / 10000, m = t / 100 % 100, d = t % 100 + k;
    if (d > month_days(y, m)) { d -= month_days(y, m); m = m % 12 + 1; }
    return put3(b, put(b, putn(b, 0, d), " "), MON, m - 1);
}

// ----- the events -----
static int from(const ev_t *e) { return (e->day - (today - C.day)) * 1440 + e->start; }   // minutes from today's 0:00
static int now_on(const ev_t *e) { int s = from(e); return !(e->flags & ALL_DAY) && s <= minute && minute < s + e->dur; }

static int put_when(char *b, const ev_t *e, int day)
{
    int s = from(e) - day * 1440, end = s + e->dur, n;
    if (e->flags & ALL_DAY || (s <= 0 && end >= 1440)) n = put(b, 0, "All day");
    else if (s < 0) n = put_time(b, put(b, 0, "Until "), end);
    else if (end > s + 1440) n = put_time(b, put(b, 0, "From "), s);
    else { n = put_clock(b, 0, s, !e->dur || s / 720 != end / 720); if (e->dur) n = put_time(b, put(b, n, " \u2013 "), end); }
    return n;
}
static const char *title_of(const ev_t *e, int *n)
{
    static char b[8 + TITLE];
    const char *s = e->len ? e->title : e->flags & HIDDEN ? "Busy" : "No title";
    int at = e->flags & TENTATIVE ? put(b, 0, "Maybe: ") : 0;
    *n = e->len ? e->len : LEN(s);
    memcpy(b + at, s, (size_t)*n);
    *n += at;
    return b;
}

/// What stands between the user and their events, in two lines; NULL: nothing.
static const char *trouble(const char **more)
{
    static const char *const T[][2] = {
        [WAITING] = { "Asking your phone", "" },
        [ASK] = { "Allow Calendar", "Answer FMC Companion on your phone." },
        [DENIED] = { "No access", "Turn on Calendar for this app in FMC Companion on your phone." },
        [UNAVAILABLE] = { "No calendar", "The phone can\u2019t read its calendar now." },
        [SILENT] = { "No answer", "Open FMC Companion on your phone." },
    };
    if (status == OK) return NULL;
    *more = T[status][1];
    return T[status][0];
}

// ----- the calendars' colours: as they are for a mark, lighter for text, darker for a card -----
static int mix(int a, int b, int k)                             // k of 256 of b
{
    int c = 0;
    for (int s = 0; s < 24; s += 8) c |= ((a >> s & 255) * (256 - k) + (b >> s & 255) * k) >> 8 << s;
    return c;
}
static int luma(int c) { return ((c >> 16 & 255) * 54 + (c >> 8 & 255) * 183 + (c & 255) * 19) >> 8; }
static int lit(int c, int y) { int l = luma(c); return l < y ? mix(c, 0xFFFFFF, (y - l) * 256 / (255 - l)) : c; }
static int deep(int c, int y) { int l = luma(c); return l > y ? mix(c, 0, (l - y) * 256 / l) : c; }
static int card(int c)                                          // no channel over 88: a red as quiet as a blue
{
    int m = 0;
    c = deep(c, 42);
    for (int s = 0; s < 24; s += 8) if ((c >> s & 255) > m) m = c >> s & 255;
    return mix(m > 88 ? mix(c, 0, (m - 88) * 256 / m) : c, 0x2A2A2C, 90);
}
static int color_of(const ev_t *e) { int c = e->color; return (c >> 11) * 255 / 31 << 16 | (c >> 5 & 63) * 255 / 63 << 8 | (c & 31) * 255 / 31; }

/// Material's scalloped disc (its "cookie").
static void cookie(float cx, float cy, float r, int c)
{
    fig_fill_circle(cx, cy, r * 0.88f, c, 1);
    for (int i = 0; i < 9; i++) { float a = i * 6.2831853f / 9; fig_fill_circle(cx + sinf(a) * r * 0.74f, cy - cosf(a) * r * 0.74f, r * 0.27f, c, 1); }
}

#define PAD 22.0f
#define CARD_W 414.0f
#define TEXT_X 46.0f                                            // right of the colour's bar
#define TEXT_W (CARD_W - TEXT_X - PAD)
#define NOTE_W 272.0f                                           // a header row's 320 less the padding
static const char HINT[] = "To see the titles, turn on \u201CShow text on the watch\u201D in FMC Companion.";
static const char *note(int day, char *b, int *n)               // a note row's text: the trouble (day 0), the hint (1)
{
    const char *more = "", *s = day ? HINT : trouble(&more);
    *n = s ? put(b, 0, s) : 0;
    if (more[0]) *n = put(b, put(b, *n, ". "), more);
    return b;
}
static float title_h(const ev_t *e) { int n; const char *s = title_of(e, &n); return fig_text_box(FIG_T_TITLE_MEDIUM, s, n, 0, 0, TEXT_W, 3, FIG_ALIGN_LEFT, 0, 1); }
static float when_h, mark_h;                                    // a line of the time's, and of the mark's (build measures them)

/// The rows from the events and the time; the list is laid out again when they changed (or to show `day` first).
static void build(int day)
{
    static row_t was[sizeof rows / sizeof rows[0]];
    int nwas = nrows, last = -1, titled = 0, top = -1, next = 0;
    memcpy(was, rows, sizeof was);
    memset(rows, 0, sizeof rows);
    nrows = busy = 0;
    const char *more;
    if (status != WAITING && trouble(&more)) rows[nrows++] = (row_t){ R_NOTE, 0, 0, 0 };
    for (int i = 0; i < C.n; i++) {
        const ev_t *e = &C.e[i];
        int s = from(e), end = s + e->dur, d = s < 0 ? 0 : s / 1440;
        if (d >= days) continue;                                // (the setting is lower than the answer's)
        if (end < minute || (end == minute && e->dur)) continue;   // over
        for (int k = d; k < days && (k == d || k * 1440 < end); k++) busy |= 1 << k;
        if (d != last) { if (day > 0 && top < 0 && d >= day) top = nrows; rows[nrows++] = (row_t){ R_DAY, 0, (int8_t)(last = d), 0 }; }
        int mark = now_on(e) ? NOW : !next && !(e->flags & ALL_DAY) && s > minute && s < 1440 ? NEXT : 0;
        next |= mark;                                           // (what's on now is before what's next)
        rows[nrows++] = (row_t){ R_EVENT, (int8_t)i, (int8_t)d, (int8_t)mark };
        titled |= !(e->flags & HIDDEN);
    }
    if (last < 0) nrows = 0;                                    // nothing to list: a message instead (draw)
    else if (!titled) rows[nrows++] = (row_t){ R_NOTE, 0, 1, 0 };
    fig_edge_button("Ask again", !month && !nrows && status != WAITING ? 9 : 0, 0);
    int h[sizeof rows / sizeof rows[0]];
    if (month || !nrows) { fig_list(h, 0, -1); return; }
    if (day == -1 && nrows == nwas && !memcmp(was, rows, sizeof was)) return;
    char b[200];
    int n;
    when_h = fig_text_box(FIG_T_BODY_MEDIUM, FIG_S("0"), 0, 0, 100, 1, FIG_ALIGN_LEFT, 0, 1);
    mark_h = fig_text_box(FIG_T_LABEL_MEDIUM, FIG_S("0"), 0, 0, 100, 1, FIG_ALIGN_LEFT, 0, 1);
    for (int i = 0; i < nrows; i++) {
        const row_t *r = &rows[i];
        if (r->kind == R_DAY) h[i] = i ? -80 : -92;
        else if (r->kind == R_NOTE) { const char *s = note(r->day, b, &n); h[i] = -(int)(fig_text_box(FIG_T_BODY_SMALL, s, n, 0, 0, NOTE_W, 4, FIG_ALIGN_CENTER, 0, 1) + (i ? 24 : 56)); }
        else h[i] = (int)(PAD + (r->mark ? mark_h + 4 : 0) + C.e[r->ev].h + 2 + when_h + (r->mark == NOW ? 18 : 0) + PAD);
    }
    fig_list(h, nrows * 4, day < 0 ? -1 : top < 0 ? 0 : top);
}

static void show(int day)                                       // day: the list from there; -2: as it was, laid out again
{
    const char *s = month ? "Month" : "Agenda";
    fig_top_bar(s, LEN(s), month ? FIG_I_GRID : FIG_I_LIST, 1);
    fig_swipe_content(month);
    build(day);
}

// ----- the phone -----
static void ask(void)
{
    double t = fig_now();
    if (!++id) id = 1;
    const uint8_t events[] = { 'R', '1', 'Q', id, 0x10, 0, (uint8_t)days, MAX_EV }, get[] = { 'R', '1', 'Q', id, 0x60, 'd', 'a', 'y', 's' };
    int r = readDays ? fig_phone_send(get, sizeof get) : fig_phone_send(events, sizeof events);
    if (r == FIG_ERR_BUSY) { nextAsk = t + 0.5; return; }
    have = 0;
    if (!askedAt) askedAt = t;
    nextAsk = t + wait_s;                                       // no answer by then: again, half as often each time
    wait_s = wait_s >= 150 ? 300 : wait_s * 2;
    if (r != FIG_OK && status != SILENT) { status = SILENT; build(-1); }
}
static void ask_now(void) { wait_s = 3; askedAt = 0; ask(); }

/// storage.get's answer: the length, then the text, '1' … '7'. Nothing set, or a phone that can't say: a week.
static void take_days(const uint8_t *m, int n)
{
    if (!m[4] && m[6] > 1 && m[5] != 1) return;                 // the length: the text comes too
    int d = !m[4] && m[5] == 1 && n == 8 && m[7] >= '1' && m[7] <= '0' + DAYS ? m[7] - '0' : DAYS;
    if (d != days) { days = d; fig_store_put(FIG_S("days"), &days, sizeof days); build(-1); }
    readDays = 0;
    ask_now();
}

static void answered(int st, double again) { status = st; askedAt = 0; wait_s = 3; nextAsk = fig_now() + again; }

static void take(const uint8_t *m, int n)                       // "R1A" id status index total record, or "R1C"
{
    if (n == 3 && m[2] == 'C') { readDays = 1; ask_now(); return; }
    if (n < 7 || m[3] != id || !askedAt) return;
    if (readDays) { take_days(m, n); return; }
    int i = m[5], total = m[6] > MAX_EV ? MAX_EV : m[6];
    if (m[4]) { answered(m[4] == 4 ? ASK : m[4] == 2 ? DENIED : UNAVAILABLE, m[4] == 4 ? 10 : 300); build(-1); return; }
    if (total) {
        if (i >= total) return;
        ev_t *e = &got[i];
        memset(e, 0, sizeof *e);
        if (n >= 15) {
            *e = (ev_t){ .color = (uint16_t)(m[13] | m[14] << 8), .day = (int8_t)m[7], .start = (uint16_t)(m[8] | m[9] << 8), .dur = (uint16_t)(m[10] | m[11] << 8), .flags = m[12] };
            e->len = (uint8_t)(n - 15 > TITLE ? TITLE : n - 15);
            for (int k = 0; k < e->len; k++) e->title[k] = m[15 + k] < ' ' ? ' ' : (char)m[15 + k];
        }
        e->h = (uint8_t)title_h(e);                             // (once, as it comes: 20 at a time take long)
        have |= 1u << i;
        if (have != (1u << total) - 1) return;
    }
    C.magic = MAGIC; C.day = today; C.minute = minute; C.n = total;
    memcpy(C.e, got, sizeof got);
    fig_store_put(FIG_S("events"), &C, 16 + total * (int)sizeof(ev_t));
    answered(OK, 300);
    build(-2);
}

static void clock_read(void)
{
    int t = fig_date(), s = fig_clock();
    today = t ? days_of(t / 10000, t / 100 % 100, t % 100) : 0;
    minute = s < 0 ? 0 : s / 60;
}

static void load(void)
{
    if (fig_store_get(FIG_S("days"), &days, sizeof days) != sizeof days || days < 1 || days > DAYS) days = DAYS;
    int n = fig_store_get(FIG_S("events"), &C, sizeof C);
    if (n < 16 || C.magic != MAGIC || C.n < 0 || C.n > MAX_EV || n < 16 + C.n * (int)sizeof(ev_t)) { C.magic = C.n = 0; return; }
    for (int i = 0; i < C.n; i++) if (C.e[i].len > TITLE) C.e[i].len = TITLE;
}

FIG_EXPORT(enter) void enter(void)
{
    if (!C.magic) load();
    clock_read();
    month = off = 0;
    slide = (spring_t){ 0, 0, 0 };
    status = WAITING;
    readDays = 1;
    ask_now();
    show(0);
}

FIG_EXPORT(step) void step(float dt)
{
    uint8_t m[FIG_PHONE_MSG];
    clock_read();
    for (int k = 0, n; k < 4 && (n = fig_phone_recv(m, sizeof m)) > 0; k++) take(m, n);
    double t = fig_now();
    if (t >= nextAsk) ask();
    if (askedAt && t - askedAt > 8 && status != SILENT) { status = SILENT; build(-1); }
    if (minute != lastMin) { lastMin = minute; build(-1); }
    spring(&slide, dt, 300, 1);
}

// ----- drawing -----
#define PITCH 48.0f                                             // a day's column; a row is 2 less
static void month_draw(int o, float x)
{
    int t = fig_date(), k = t / 10000 * 12 + t / 100 % 100 - 1 + o, y = k / 12, mo = k % 12;
    char b[24];
    if (!t) return;
    int l = y == t / 10000 ? put(b, 0, MONTH[mo]) : putn(b, put(b, put3(b, 0, MON, mo), " "), y);
    fig_text(FIG_T_TITLE_MEDIUM, b, l, 233 + x, 90, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    for (int i = 0; i < 7; i++) fig_text(FIG_T_LABEL_SMALL, DAY + 3 * i, 1, 233 + x + (i - 3) * PITCH, 124, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 0.7f);
    int first = days_of(y, mo + 1, 1), lead = weekday(first), n = month_days(y, mo + 1);
    for (int d = 0, run; d < n; d += run) {                     // the days shown in the agenda, a pill a row
        int c = (lead + d) % 7, ahead = first + d - today;
        for (run = 1; c + run < 7 && d + run < n && ahead + run != 0 && ahead + run != days; ) run++;
        if (ahead < 0 || ahead >= days) continue;
        fig_fill_rrect(233 + x + (c - 3) * PITCH - 22, 138 + (lead + d) / 7 * (PITCH - 2), (run - 1) * PITCH + 44, 44, 22, FIG_C_SURFACE_CONTAINER, 1);
    }
    for (int d = 0; d < n; d++) {
        float cx = 233 + x + ((lead + d) % 7 - 3) * PITCH, cy = 160 + (lead + d) / 7 * (PITCH - 2);
        int ahead = first + d - today, on = !ahead;
        if (on) cookie(cx, cy, 25, FIG_C_PRIMARY);
        fig_text(FIG_T_LABEL_MEDIUM, b, putn(b, 0, d + 1), cx, cy - (ahead >= 0 && ahead < days ? 4 : 0), FIG_ALIGN_MIDDLE,
                 on ? FIG_C_ON_PRIMARY : FIG_C_ON_SURFACE, ahead < 0 ? 0.45f : 1);
        if (ahead < 0 || ahead >= days) continue;
        int dot[3], nd = 0;                                     // up to three calendars' colours
        for (int i = 0; i < C.n && nd < 3; i++) {
            const ev_t *e = &C.e[i];
            int s = from(e) - ahead * 1440, end = s + e->dur, k = 0, c = lit(color_of(e), 110);
            if (s >= 1440 || end < 0 || (end <= 0 && e->dur) || (on && end < minute)) continue;
            while (k < nd && dot[k] != c) k++;
            if (k == nd) dot[nd++] = c;
        }
        for (int i = 0; i < nd; i++) fig_fill_circle(cx + (i * 2 - nd + 1) * 4.5f, cy + 14, 3.5f, on ? FIG_C_ON_PRIMARY : FIG_RGB(dot[i]), 1);
    }
}

FIG_EXPORT(draw) void draw(void)
{
    if (month) {
        float x = roundf(slide.v);
        month_draw(off, x);
        if (x) month_draw(off + (x > 0 ? -1 : 1), x + (x > 0 ? -466 : 466));
        return;
    }
    if (nrows) return;                                          // (the list is the OS's to draw)
    const char *more = days == DAYS ? "The week ahead is free." : days > 1 ? "The days ahead are free." : "Today is free.", *s = trouble(&more);
    if (!s) s = "No events";
    float y = status == WAITING ? 184 : 134;
    cookie(233, y, 52, FIG_C_PRIMARY);
    fig_icon(status == OK ? FIG_I_CHECK : status == SILENT ? FIG_I_REFRESH : status == WAITING ? FIG_I_TIMELAPSE : FIG_I_LOCK, 233, y, 52, FIG_C_ON_PRIMARY, 1);
    fig_text(FIG_T_TITLE_LARGE, s, LEN(s), 233, y + 86, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    fig_text_box(FIG_T_BODY_MEDIUM, more, LEN(more), 43, y + 110, 380, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
}

FIG_EXPORT(list_row) void list_row(int i, float w, float h, float r, int pressed)
{
    (void)pressed;                                              // (a card has nothing to open)
    if (i < 0 || i >= nrows) return;
    const row_t *R = &rows[i];
    char b[200];
    int n;
    if (R->kind == R_DAY) {                                     // "Today 17 Oct", "Thu 22 Oct": the date quieter
        const char *name = R->day == 0 ? "Today" : R->day == 1 ? "Tomorrow" : DAY + 3 * weekday(today + R->day);
        int l = R->day < 2 ? LEN(name) : 3;
        n = put_date(b, R->day);
        float a = fig_text_width(FIG_T_TITLE_MEDIUM, name, l) + 10, x = (w - a - fig_text_width(FIG_T_TITLE_MEDIUM, b, n)) / 2;
        fig_text(FIG_T_TITLE_MEDIUM, name, l, x, 32, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
        fig_text(FIG_T_TITLE_MEDIUM, b, n, x + a, 32, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE_VARIANT, 0.65f);
        return;
    }
    if (R->kind == R_NOTE) {
        const char *s = note(R->day, b, &n);
        fig_text_box(FIG_T_BODY_SMALL, s, n, PAD, i ? 12 : 44, NOTE_W, 4, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        return;
    }
    const ev_t *e = &C.e[R->ev];
    int on = R->mark == NOW, c = color_of(e), pastel = lit(c, 185), ink = deep(c, 24), s0 = from(e);
    fig_fill_rrect(0, 0, w, h, r, FIG_RGB(on ? pastel : card(c)), 1);
    fig_fill_rrect(22, PAD + 2, 8, h - 2 * PAD - 4, 4, FIG_RGB(on ? ink : lit(c, 110)), 1);
    float y = PAD;
    if (R->mark) {
        if (on) n = put(b, put_min(b, put(b, 0, "Now \u00B7 "), s0 + e->dur - minute), " left");
        else n = put_min(b, put(b, 0, "In "), s0 - minute);
        fig_text(FIG_T_LABEL_MEDIUM, b, n, TEXT_X, y, FIG_ALIGN_LEFT, FIG_RGB(on ? ink : pastel), 1);
        y += mark_h + 4;
    }
    const char *s = title_of(e, &n);
    fig_text_box(FIG_T_TITLE_MEDIUM, s, n, TEXT_X, y, TEXT_W, 3, FIG_ALIGN_LEFT, on ? FIG_RGB(ink) : FIG_C_ON_SURFACE, 1);
    y += e->h + 2;
    fig_text_box(FIG_T_BODY_MEDIUM, b, put_when(b, e, R->day), TEXT_X, y, TEXT_W, 1, FIG_ALIGN_LEFT, FIG_RGB(on ? ink : pastel), on ? 0.8f : 1);
    if (on) {                                                   // how much of it is over
        fig_fill_rrect(TEXT_X, h - PAD - 6, TEXT_W, 8, 4, FIG_RGB(ink), 0.25f);
        fig_fill_rrect(TEXT_X, h - PAD - 6, fmaxf(8, TEXT_W * (minute - s0) / e->dur), 8, 4, FIG_RGB(ink), 1);
    }
}

// ----- the hand -----
static void turn(int by) { off += by; slide.v += by * 466; }    // the new page where the old one's neighbour is
FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    static float x0;
    (void)dy;
    if (!month) return 0;
    if (phase == FIG_DRAG_BEGIN) { if (axis) return 0; x0 = slide.v; return 1; }
    slide.v = slide.to = x0 + dx; slide.sp = 0;
    if (slide.v > 466) slide.v = slide.to = 466;
    if (slide.v < -466) slide.v = slide.to = -466;
    if (phase == FIG_DRAG_END) {
        slide.to = 0; slide.sp = v;
        if (slide.v > 120 || v > 600) turn(-1); else if (slide.v < -120 || v < -600) turn(1);
    }
    return 1;
}
FIG_EXPORT(rotary) int rotary(int detents)
{
    if (!month) return 0;                                       // (the list's)
    slide.v = 0;
    turn(detents > 0 ? 1 : -1);
    return 1;
}
FIG_EXPORT(tap) void tap(float x, float y)
{
    if (!month) return;
    int c = (int)floorf((x - 233) / PITCH + 3.5f), r = (int)floorf((y - 160) / (PITCH - 2) + 0.5f), t = fig_date(), mo = t / 10000 * 12 + t / 100 % 100 - 1 + off;
    if (!t || c < 0 || c > 6 || r < 0) return;
    int first = days_of(mo / 12, mo % 12 + 1, 1), k = first + r * 7 + c - weekday(first) - today;
    if (k < 0 || k >= days || !(busy >> k & 1)) return;
    fig_sfx(FIG_SFX_CLICK);
    month = 0;
    show(k);
}
FIG_EXPORT(edge_tap) void edge_tap(void) { status = WAITING; ask_now(); build(-1); }

FIG_EXPORT(menu_count) int menu_count(int m) { return m ? 0 : 3; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    (void)m;
    char next[] = "The next 7 days";
    next[9] = (char)('0' + days);
    if (i == 0) { fig_menu_row(FIG_S("Agenda"), days > 1 ? next : "Today", days > 1 ? (int)sizeof next - 1 : 5, FIG_I_LIST); return FIG_ROW_CHOICE | (month ? 0 : FIG_ROW_ON); }
    if (i == 1) { fig_menu_row(FIG_S("Month"), FIG_S(""), FIG_I_GRID); return FIG_ROW_CHOICE | (month ? FIG_ROW_ON : 0); }
    char b[32];
    int n = 0;
    if (C.magic) n = C.day == today ? put_time(b, put(b, 0, "Updated "), C.minute) : put(b, 0, "Updated before today");
    fig_menu_row(FIG_S("Refresh"), b, n, FIG_I_REFRESH);
    return FIG_ROW_ACTION | FIG_ROW_APART;
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    (void)m;
    if (i == 2) { ask_now(); return; }
    month = i; off = 0;
    slide = (spring_t){ 0, 0, 0 };
    show(0);
}
