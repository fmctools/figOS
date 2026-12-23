// Notifications: a card that slides down from the top over whatever shows (spring 350/0.75), with a sound, for 4 s; a
// tap opens it (the app's on_tap), a swipe up puts it away. One at a time; a new one replaces the one showing.
// Every notification is also kept, newest first, for the notifications list left of the watch face (home.c): the last
// FIG_NOTES_MAX; opening one (from the card or the list) removes it, as Wear's auto-cancel does. One with nothing to
// open (no on_tap, no app of figOS's: a phone's message) opens as a screen with its whole text, and stays in the list.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "fig_os.h"
#include "fig_clock.h"
#include "esp_heap_caps.h"
#include "fig_notify.h"
#include "fig_wasm.h"
#include "fig_notifications.h"
#include "secret.h"
#include "fig_device.h"
#include "figos.h"
#include "fig_list_detail.h"
#include "fig_textview.h"
#include "widgets.h"

#define C 233.0f

// ----- the kept notifications -----

typedef struct {
    fig_note_t n;
    void (*tap)(void *);
    void *ctx;
    bool hasData;
    uint8_t data[32];
} rec_t;

static rec_t *recs;                  // FIG_NOTES_MAX, PSRAM; recs[0] the newest
static int nrecs, unread;
static uint32_t nextId = 1, version;

// ----- notification-source names and per-app grants -----

typedef struct { uint32_t bit; const char *token, *label; } source_t;
static const source_t SOURCES[] = {
    { FIG_NOTIFY_SOURCE_MESSAGES,  "messages",  "Messages" },
    { FIG_NOTIFY_SOURCE_WHATSAPP,  "whatsapp",  "WhatsApp" },
    { FIG_NOTIFY_SOURCE_TELEGRAM,  "telegram",  "Telegram" },
    { FIG_NOTIFY_SOURCE_MESSENGER, "messenger", "Messenger" },
    { FIG_NOTIFY_SOURCE_FACEBOOK,  "facebook",  "Facebook" },
    { FIG_NOTIFY_SOURCE_INSTAGRAM, "instagram", "Instagram" },
    { FIG_NOTIFY_SOURCE_DISCORD,   "discord",   "Discord" },
    { FIG_NOTIFY_SOURCE_GMAIL,     "gmail",     "Gmail" },
    { FIG_NOTIFY_SOURCE_OUTLOOK,   "outlook",   "Outlook" },
    { FIG_NOTIFY_SOURCE_PHONE,     "phone",     "Phone" },
    { FIG_NOTIFY_SOURCE_OTHER,     "other",     "Other apps" },
};
#define NSOURCES (sizeof SOURCES / sizeof SOURCES[0])

typedef struct { const fig_app_t *app; uint32_t mask; bool loaded; } access_t;
static access_t accessCache[FIG_APPS_MAX];

uint32_t fig_notification_source_from_name(const char *name)
{
    if (!name) return 0;
    if (!strcmp(name, "all")) return FIG_NOTIFY_SOURCE_ALL;
    for (unsigned i = 0; i < NSOURCES; i++) if (!strcmp(name, SOURCES[i].token)) return SOURCES[i].bit;
    return 0;
}
uint32_t fig_notification_source_at(unsigned index) { return index < NSOURCES ? SOURCES[index].bit : 0; }
const char *fig_notification_source_name(uint32_t source)
{
    for (unsigned i = 0; i < NSOURCES; i++) if (SOURCES[i].bit == source) return SOURCES[i].label;
    return "Other apps";
}
static void access_key(const fig_app_t *app, char key[16])
{
    uint32_t h = 2166136261u;
    const char *id = app && app->id ? app->id : "";
    for (const unsigned char *c = (const unsigned char *)id; *c; c++) h = (h ^ *c) * 16777619u;
    snprintf(key, 16, "na%08x", (unsigned)h);
}
static access_t *access_slot(const fig_app_t *app, bool create)
{
    access_t *empty = NULL;
    for (unsigned i = 0; i < FIG_APPS_MAX; i++) {
        if (accessCache[i].app == app) return &accessCache[i];
        if (!accessCache[i].app && !empty) empty = &accessCache[i];
    }
    if (!create || !empty) return NULL;
    empty->app = app;
    return empty;
}
uint32_t fig_notification_access(const fig_app_t *app)
{
    if (!app || !app->id) return 0;
    access_t *slot = access_slot(app, true);
    if (!slot) return 0;
    if (!slot->loaded) {
        char key[16]; uint32_t mask = 0;
        access_key(app, key);
        if (secret_get(key, &mask, sizeof mask) == (int)sizeof mask) slot->mask = mask;
        slot->loaded = true;
    }
    return slot->mask & app->notification_sources;
}
void fig_notification_access_set(const fig_app_t *app, uint32_t allowed_sources)
{
    if (!app || !app->id) return;
    allowed_sources &= app->notification_sources;
    char key[16]; access_key(app, key);
    bool ok = allowed_sources ? secret_set(key, &allowed_sources, sizeof allowed_sources) : secret_erase(key);
    if (!ok) { printf("@APP notifications %s: couldn't save access\n", app->id); return; }
    access_t *slot = access_slot(app, true);
    if (slot) { slot->mask = allowed_sources; slot->loaded = true; }
    printf("@APP notifications %s: 0x%03lx allowed\n", app->id, (unsigned long)allowed_sources);
}
void fig_notification_access_forget(const fig_app_t *app)
{
    if (!app || !app->id) return;
    char key[16]; access_key(app, key); secret_erase(key);
    access_t *slot = access_slot(app, false);
    if (slot) memset(slot, 0, sizeof *slot);
}
static const fig_app_t *notification_handler(uint32_t source)
{
    const fig_app_t *best = NULL;
    for (int i = 0; i < fig_app_count(); i++) {
        const fig_app_t *candidate = fig_app_at(i);
        if (!candidate || !(candidate->notification_sources & source) ||
            !(fig_notification_access(candidate) & source) || (!candidate->on_open && !candidate->on_notification)) continue;
        if (!best || candidate->notification_priority > best->notification_priority) best = candidate;
    }
    return best;
}
static bool route_notification(const fig_app_t *sourceApp, const char *title, const char *text, uint32_t id, time_t wall)
{
    // Notifications without a phone-source descriptor (including OS/system notifications) belong to Other apps.
    // This lets an app that requested all/other handle them too, while a subset request stays narrowly scoped.
    uint32_t source = sourceApp ? sourceApp->notification_source : 0;
    if (!source) source = FIG_NOTIFY_SOURCE_OTHER;
    const fig_app_t *target = notification_handler(source);
    if (!target) return false;
    fig_notification_t notification = {
        .source = source,
        .source_name = fig_notification_source_name(source),
        .title = title ? title : "",
        .text = text ? text : "",
        .id = id,
        .time = wall > 1700000000 ? (uint32_t)wall : 0,
    };
    printf("@APP notification route source=%s app=%s priority=%d id=%lu time=%lu from=\"%s\"\n", notification.source_name,
           target->id, (int)target->notification_priority, (unsigned long)notification.id, (unsigned long)notification.time,
           notification.title);
    if (target->on_open) target->on_open();
    if (target->on_notification) target->on_notification(&notification);
    return true;
}

static void keep(const fig_app_t *app, const char *title, const char *text, void (*tap)(void *), void *ctx, const void *data, int n)
{
    if (!recs) recs = heap_caps_calloc(FIG_NOTES_MAX, sizeof(rec_t), MALLOC_CAP_SPIRAM);
    if (!recs) return;
    if (nrecs == FIG_NOTES_MAX) nrecs--;                       // the oldest goes
    memmove(&recs[1], &recs[0], nrecs * sizeof(rec_t));
    rec_t *r = &recs[0];
    memset(r, 0, sizeof *r);
    r->n.app = app; r->n.id = nextId++; r->n.t = fig_now(); r->n.wall = time(NULL);
    snprintf(r->n.title, sizeof r->n.title, "%s", title ? title : "");
    snprintf(r->n.text, sizeof r->n.text, "%s", text ? text : "");
    r->tap = tap; r->ctx = ctx;
    if (data && n > 0) { r->hasData = true; memcpy(r->data, data, n > 32 ? 32 : n); }
    nrecs++; unread++; version++;
}

void fig_note_set_time(time_t wall)
{
    if (recs && nrecs && wall > 1700000000) recs[0].n.wall = wall;
}

void fig_note_keep(const fig_app_t *app, const char *title, const char *text, time_t wall)
{
    keep(app, title, text, NULL, NULL, NULL, 0);
    if (recs && nrecs && wall) recs[0].n.wall = wall;
}

int fig_notes_count(void) { return nrecs; }
const fig_note_t *fig_note_at(int i) { return i >= 0 && i < nrecs ? &recs[i].n : NULL; }
int fig_note_find(uint32_t id) { for (int i = 0; i < nrecs; i++) if (recs[i].n.id == id) return i; return -1; }
uint32_t fig_notes_version(void) { return version; }
int fig_notes_unread(void) { return unread; }
void fig_notes_seen(void) { unread = 0; }

void fig_note_dismiss(int i)
{
    if (i < 0 || i >= nrecs) return;
    memmove(&recs[i], &recs[i + 1], (nrecs - i - 1) * sizeof(rec_t));
    nrecs--; version++;
    if (unread > nrecs) unread = nrecs;
}

void fig_notes_clear(void) { nrecs = 0; unread = 0; version++; }

// ----- a notification read whole: its app's icon, the title, the app and the time, the text -----

static fig_textview_t *TV;           // ponytail: ~70 KB of PSRAM kept from the first one read; free it on leaving if short
static const fig_app_t *readApp;
static char readMeta[64];

static void read_header(fig_textview_t *tv, const fig_xf_t *f, float a, float y)
{
    fig__set_theme(fig_theme_for_seed(fig_app_seed(readApp)));
    fig_app_icon(f, a * fmaxf(0, fminf(1, (y + 24) / 56)), readApp, C, y, 56);   // fades as it leaves at the top
    fig__set_theme(NULL);
}
static void read_raw(bool on, float x, float y, double t) { fig_textview_touch(TV, on, x, y, t); }
static void read_step(float dt) { fig_textview_step(TV, dt); }
static void read_draw(const fig_xf_t *f, float a) { fig_textview_draw(TV, f, a); }
static const fig_screen_t READ = { .name = "notification", .step = read_step, .draw = read_draw, .raw = read_raw };

static void read_note(const fig_note_t *n)
{
    if (!TV) {
        TV = fig_textview_alloc(NULL);
        if (!TV) return;
        TV->title_first_line = true; TV->meta = readMeta; TV->header_h = 40; TV->draw_header = read_header;
    }
    char when[16], s[sizeof n->title + sizeof n->text + 1];
    fig_note_when(n, when, sizeof when);
    readApp = n->app;
    snprintf(readMeta, sizeof readMeta, "%s \xC2\xB7 %s", n->app ? n->app->name : "System", when);
    fig_textview_set(TV, s, snprintf(s, sizeof s, "%s\n%s", n->title, n->text));
    if (fig_nav_top() != &READ) fig_nav_push(&READ, FIG_ENTER_PUSH);
}

static void run_tap(const fig_app_t *app, void (*tap)(void *), void *arg, const char *title, const char *text,
                    uint32_t id, time_t wall)
{
    if (tap) { tap(arg); return; }                 // an explicit per-notification action always wins
    if (route_notification(app, title, text, id, wall)) return;
    if (app && app->on_open) app->on_open();       // the source app's normal behaviour when no handler is granted
}

void fig_note_open(int i)
{
    if (i < 0 || i >= nrecs) return;
    // with nothing to run it is read whole, unless an app was granted this source
    const fig_app_t *from = recs[i].n.app;
    uint32_t source = from && from->notification_source ? from->notification_source : FIG_NOTIFY_SOURCE_OTHER;
    if (!recs[i].tap && !(from && from->on_open) && !notification_handler(source)) { read_note(&recs[i].n); return; }
    rec_t r = recs[i];                                         // a copy: the tap may notify again
    static uint8_t data[32];                                   // the data the tap is handed lives here meanwhile
    memcpy(data, r.data, sizeof data);
    fig_note_dismiss(i);
    run_tap(r.n.app, r.tap, r.hasData ? data : r.ctx, r.n.title, r.n.text, r.n.id, r.n.wall);
}

void fig_note_when(const fig_note_t *n, char *out, int len)
{
    if (n->wall > 1700000000) {
        struct tm tm;
        localtime_r(&n->wall, &tm);
        fig__clock_hm(&tm, out, (size_t)len, false);     // 12 or 24 h (sys/clock.c)
        return;
    }
    int s = (int)(fig_now() - n->t);
    if (s < 60) snprintf(out, len, "now");
    else if (s < 3600) snprintf(out, len, "%d min", s / 60);
    else snprintf(out, len, "%d h", s / 3600);
}

// ----- the arriving card -----

static struct {
    const fig_app_t *app;
    char title[64], text[184];
    uint32_t id;                     // its kept copy
    bool on;
    double t;
    fig_spring_t y;                      // 0 hidden … 1 down
    bool down, moved;
    float x0, y0, dy;
} N;

void fig_notify_with(const fig_app_t *app, const char *title, const char *text, void (*on_tap)(void *data), const void *data, int n)
{
    keep(app, title, text, on_tap, NULL, data, n);
    if (fig__dnd_now()) return;                // do not disturb: the list only
    N.app = app; N.id = nextId - 1;
    snprintf(N.title, sizeof N.title, "%s", title ? title : "");
    snprintf(N.text, sizeof N.text, "%s", text ? text : "");
    if (!N.on) fig_spring_init(&N.y, 0, FIG_SPRING_WEAR_EXPRESSIVE_DEFAULT_SPATIAL, 0.001f);
    fig_spring_to(&N.y, 1);
    N.on = true; N.t = 0; N.dy = 0;
    fig_sfx(FIG_SFX_NOTIFY);
    { extern void fig__leds_notify(const fig_app_t *app); fig__leds_notify(app); }
}

void fig_notify(const fig_app_t *app, const char *title, const char *text, void (*on_tap)(void *ctx), void *ctx)
{
    fig_notify_with(app, title, text, NULL, NULL, 0);
    if (recs && nrecs) { recs[0].tap = on_tap; recs[0].ctx = ctx; }
}

static void hide(void) { fig_spring_to(&N.y, 0); }

void fig_notify_step(float dt)
{
    if (!N.on) return;
    N.t += dt;
    if (N.t > 4 && !N.down) hide();
    fig_spring_step(&N.y, dt);
    if (N.y.target == 0 && !fig_spring_moving(&N.y)) N.on = false;
}

// the card: x 39, 388 wide, under the TimeText, its top at 60 when down
static float card_h(void)
{
    const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, N.text, 388 - 56 - 64, 2, FIG_TEXT_LEFT);
    return fmaxf(112, 22 + 32 + (t ? t->box_h : 32) + 22);
}

static float card_top(void) { return -card_h() - 10 + (60 + card_h() + 10) * N.y.value + fminf(0, N.dy); }

void fig_notify_draw(void)
{
    if (!N.on) return;
    fig__set_theme(fig_theme_for_seed(N.app ? fig_app_seed(N.app) : fig_system_seed()));
    const fig_theme_t *th = fig_theme();
    fig_xf_t f = FIG_XF_ID;
    float top = card_top(), h = card_h();
    fig_rrect(&f, 39, top, 388, h, 52, th->surfaceContainerHigh, 1);
    if (N.app && (N.app->icon_image || N.app->draw_icon)) fig_app_icon(&f, 1, N.app, 39 + 28 + 24, top + h / 2, 48);
    else { fig_circle(&f, 39 + 28 + 24, top + h / 2, 24, th->primaryContainer, 1); fig_icon(&f, N.app ? N.app->icon : FIG_ICON_INFO, 39 + 52, top + h / 2, 28, th->onPrimaryContainer, 1); }
    float tx = 39 + 28 + 48 + 16;
    fig_layer(fig_text_layer(&FIG_TYPE_TITLE_SMALL, N.title, 388 - 56 - 64, 1, FIG_TEXT_LEFT), &f, tx, top + 22, th->tertiary, 1);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, N.text, 388 - 56 - 64, 2, FIG_TEXT_LEFT), &f, tx, top + 22 + 32, th->onSurface, 1);
    fig__set_theme(NULL);
}

void fig_notify_touch_cancel(void) { N.down = false; N.dy = 0; }

bool fig_notify_touch(bool on, float x, float y)
{
    if (on && !N.down) {
        if (!N.on || N.y.target == 0) return false;
        float top = card_top();
        if (y < top || y > top + card_h() || x < 39 || x > 427) return false;
        N.down = true; N.moved = false; N.x0 = x; N.y0 = y; N.dy = 0;
    }
    if (!N.down) return false;
    if (on) {
        N.dy = y - N.y0;
        if (fabsf(N.dy) > 16 || fabsf(x - N.x0) > 16) N.moved = true;
        return true;
    }
    N.down = false;
    if (N.dy < -40) { N.y.value += N.dy / (60 + card_h() + 10); N.dy = 0; hide(); return true; }   // swiped up (kept in the list)
    N.dy = 0;
    if (!N.moved) {
        hide(); fig_sfx(FIG_SFX_CLICK);
        int i = fig_note_find(N.id);
        if (i >= 0) fig_note_open(i);
        else if (!route_notification(N.app, N.title, N.text, N.id, 0) && N.app && N.app->on_open) N.app->on_open();    // already cleared from the list: route or source app
    }
    return true;
}

bool fig_notify_showing(void) { return N.on; }
