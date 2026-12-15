// Notes, version 2 (design/round-shell/notes.md).
// Your notes in Apple Notes › figOS on the Mac, read and edited here.
// figOS's reference app for Link L2 (fig_link.h) and the text view (textview.h, API 1.14).
//
//   list      the notes the Mac's host lists (note/list; cached for when it sleeps), newest first; nothing made up: no
//             samples, no chips, no permanent mic, no clock. Empty: "No notes yet". Settings is the last row, set apart:
//             a page pushed from the content. The top bar: one blind button, "Quick note" (the mic): its blind is the
//             recording (a tool blind, API 1.14): it comes down already recording, keeps its handle and goes back up,
//             and every way it goes up saves (✓, a swipe up, a tap below it, back, the top button); × deletes it, with
//             "Deleted · Undo" for 4 s. The top button on the list starts a Quick note too. A clip with no
//             speech in it is not kept (fig_mic_speech). The note lands at once ("Voice note · 0:04", "Transcribing on
//             Mac"); note/saved fills in the cleaned text and its title.
//   note      pushed from its row, no top bar: the text view (the title wrapped to the glass, the date under it, the
//             body in a column). Tap: the cursor; double-tap or hold: a word; handles and the loupe; undo · mic ·
//             delete. Edits go to the Mac as note/edit ops, batched (a 2 s pause, and always on leaving); dictation goes
//             as a note/dictate file and comes back as note/dictated (cleaned to fit the words around it). A note made
//             on the Mac is read only ("Edit it on your Mac").
//   settings  pushed from the list's last row: where notes go, Show Mac notes, Clean up dictation, the microphone.
//
// Messages (Notes' own, version 2: link/examples/notes/README.md; the host is link/examples/notes):
//   device → host  durable file note/voice (IMA ADPCM WAV) meta {"id","at","ms","rate","codec"}
//                  durable note/edit {"id","base","rev","ops":[[at,del,ins]]}   offsets in UTF-8 bytes of the text at base
//                  durable file note/dictate meta {"id","d","ms","before","after","sel"?}   (sel: the words it replaces)
//                  live note/dictate/audio {"d","at"}\n+bytes, then REQ note/dictate/live {…meta,"bytes"} → as note/dictated:
//                  the fast path while the Mac is there and says notes.dictate.live; any failure: the durable file
//                  durable note/add {"id","text","at","src"} (the console's `notes add`, for a board on a desk)
//                  REQ status {} · REQ note/list {"from"} · REQ note/get {"id","from"} · REQ settings {"pane"}
//   host → device  durable note/saved {"id","title","text","more"?,"rev","where","later"?} · note/synced {"id","rev"} ·
//                  note/changed {"id","rev","title","text",…} · note/gone {"id"} · note/dictated {"id","d","text","raw"?,"error"?}
//                  MSG status {…}
#include "notes.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "adpcm.h"
#include "cJSON.h"
#include "figos.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"

static const char *TAG = "notes";

#define C 233.0f
#define MAXN 40                          // notes in the list
#define ROW_H 116
#define SET_W 280
#define SET_H 84
#define BLIND_E 404.0f                   // the Quick note blind's bottom edge (its handle in the last 44 px)
#define CAP_Y 168.0f                     // its ×, level and ✓
#define CAP_X 112.0f
#define CAP_OK 354.0f
#define CAP_R 40.0f
#define MAX_S 30.0f                      // the mic service's limit
#define EDIT_PAUSE 2.0                   // edits go to the Mac after this long without another (and on leaving)
#define TOAST_BOTTOM 408.0f                 // a toast's bottom edge: low enough to leave the list, inside the glass's chord
#define LEVELS 24

enum { ST_QUEUED, ST_DELIVERED, ST_SAVED, ST_SAVING };   // SAVING: in memory, on its way to flash (a restart would lose it)
typedef struct {
    char id[24];                         // the host's id: the device's "n…" for a note made here, "mac:…" for the Mac's
    char title[64], prev[100];
    uint32_t at;                         // unix seconds (0: unknown)
    int rev;
    uint8_t ro, later, pending, st;      // pending: a Quick note the Mac hasn't written up yet (st: where it is)
    uint16_t ms100;                      // a pending voice note's length, tenths of a second
    uint64_t msg;                        // its Link message
} note_t;

static struct {
    note_t n[MAXN];
    int count, ver;
    note_t *tmp;                         // a note/list being gathered (MAXN, PSRAM)
    int ntmp, listReq;
    double listAt;
    bool wasReach;
    // the host's status (cached: what shows while the Mac sleeps)
    char where[64], folder[32], transcriber[16], cleaner[16], needPane[16], needMsg[160];
    int statusReq, settingsReq;
    double statusAt;
    bool showMac, cleanUp;
    // Quick note: the recording in the blind
    bool recording, drop;
    float level[LEVELS]; int li;
    uint8_t *undoWav; size_t undoLen; uint32_t undoMs; double undoUntil;   // × keeps it 4 s for Undo
    // the open note
    struct { char id[24]; bool ro, loaded, dirty, gone; int rev, getReq; uint32_t at; double editT, retryAt; char *buf; int got; char meta[48]; } o;
    char *base; int baseLen;             // the text as the Mac last has it (the ops are against it)
    uint32_t dict;                       // the dictation in flight (its pill's id; "d<n>" on the wire)
    bool dictWaitingMac;
    double dictT0;                       // when the mic was let go (the log's "release → note/dictated")
    char dictSel[204];                   // the selected words it replaces (meta "sel"), ≤ 200 bytes
    // the live path: the clip as live messages, then a request (its reply is note/dictated); kept for the durable file
    struct { bool on; uint32_t d; uint8_t *wav; size_t sz, at; char *meta, *req; uint8_t *buf; int rid; double prog; } lv;
    // a toast: a card with a line, maybe an action (Undo)
    struct { char s[64]; double t0, dur; void (*act)(void); } toast;
    char barLabel[24], sWhere[72], sClean[56], sMic[48];
    fig_link_status_t ls;                // the Link's state, when it's a problem: a card on top of the list (link_status.h)
    uint32_t lsSig;
    double lsAt;
} *Np;
#define N (*Np)

static fig_textview_t *TV;
static fig_list_t *L, *SL;
static int shownVer = -1;
static const fig_menu_t QUICK;
static const fig_top_bar_t *bar_now(void);
static fig_screen_t NOTE;                // (not const: .swipe follows the text view: only the left edge goes back while editing)
static const fig_screen_t MAIN, SETTINGS;

static void title_copy(char *out, size_t n, const char *s, int len);
static uint32_t wall(void) { time_t t = time(NULL); return t > 1700000000 ? (uint32_t)t : 0; }
static bool reachable(void) { return fig_link_reachable(&NOTES_APP); }
static uint32_t host_id(void)
{
    fig_link_host_t h[2];
    int n = fig_link_hosts(&NOTES_APP, h, 2);
    for (int i = 0; i < n; i++) if (h[i].granted) return h[i].id;
    return 0;
}
typedef enum { S_NO_HOST, S_DENIED, S_READY } state_t;
static state_t state(void)
{
    fig_link_perm_t p = fig_link_permission(&NOTES_APP, 0);
    return p == FIG_LINK_ASK ? S_NO_HOST : p == FIG_LINK_DENIED ? S_DENIED : S_READY;
}

static void toast(const char *s, double dur, void (*act)(void))
{
    snprintf(N.toast.s, sizeof N.toast.s, "%s", s);
    N.toast.t0 = fig_now(); N.toast.dur = dur; N.toast.act = act;
    ESP_LOGI(TAG, "%s", s);
}
static bool toast_on(void) { return N.toast.s[0] && fig_now() - N.toast.t0 < N.toast.dur; }

/// "15:28" today, "Wed" this week, "19 Oct" before.
static void when(uint32_t at, char *out, size_t n)
{
    out[0] = 0;
    if (!at) return;
    time_t t = (time_t)at, now = time(NULL);
    struct tm tm, nt;
    localtime_r(&t, &tm); localtime_r(&now, &nt);
    if (tm.tm_yday == nt.tm_yday && tm.tm_year == nt.tm_year) strftime(out, n, "%H:%M", &tm);
    else if (now - t < 6 * 86400 && now >= t) strftime(out, n, "%a", &tm);
    else { strftime(out, n, "%d %b", &tm); if (out[0] == '0') memmove(out, out + 1, strlen(out)); }   // (19 Oct, 3 Nov)
}

// ----- the list, cached in settings ("nts.list") -----

/// s cut back to n bytes or fewer, never inside a character.
static void utf8_cut(char *s, size_t n)
{
    size_t k = strlen(s);
    if (k <= n) return;
    k = n;
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;   // s[k] starts the character that didn't fit
    s[k] = 0;
}


static bool save_list(void)
{
    cJSON *a = cJSON_CreateArray();
    int k = 0;
    for (int i = 0; i < N.count && k < 24; i++) {
        note_t *x = &N.n[i];
        cJSON *o = cJSON_CreateObject();
        char p[44];
        snprintf(p, sizeof p, "%s", x->prev);
        utf8_cut(p, 40);
        cJSON_AddStringToObject(o, "i", x->id); cJSON_AddStringToObject(o, "t", x->title); cJSON_AddStringToObject(o, "p", p);
        cJSON_AddNumberToObject(o, "a", x->at); cJSON_AddNumberToObject(o, "r", x->rev);
        if (x->ro) cJSON_AddNumberToObject(o, "o", 1);
        if (x->pending) {
            char m[20];
            snprintf(m, sizeof m, "%016llx", (unsigned long long)x->msg);
            cJSON_AddNumberToObject(o, "w", x->ms100); cJSON_AddNumberToObject(o, "s", x->st); cJSON_AddStringToObject(o, "m", m);
        }
        cJSON_AddItemToArray(a, o);
        k++;
    }
    char *s = cJSON_PrintUnformatted(a);
    // an NVS string holds at most 4,000 bytes: with long titles the last notes leave the cache until it fits
    while (s && strlen(s) >= 4000 && cJSON_GetArraySize(a) > 0) {
        cJSON_free(s);
        cJSON_DeleteItemFromArray(a, cJSON_GetArraySize(a) - 1);
        s = cJSON_PrintUnformatted(a);
    }
    cJSON_Delete(a);
    bool ok = s && fig_settings_set(&NOTES_APP, "nts.list", s);
    if (s) cJSON_free(s);
    return ok;
}

static const char *jstr(const cJSON *o, const char *k) { const cJSON *v = cJSON_GetObjectItem(o, k); return cJSON_IsString(v) ? v->valuestring : NULL; }
static double jnum(const cJSON *o, const char *k, double d) { const cJSON *v = cJSON_GetObjectItem(o, k); return cJSON_IsNumber(v) ? v->valuedouble : d; }

/// A preview from a note's text: the lines after the first, joined.
static void preview_of(const char *text, char *out, size_t n)
{
    const char *p = strchr(text, '\n');
    size_t k = 0;
    if (p) for (p++; *p && k + 1 < n; p++) { char c = *p == '\n' ? ' ' : *p; if (c == ' ' && (k == 0 || out[k - 1] == ' ')) continue; out[k++] = c; }
    out[k] = 0;
    // (copied byte by byte up to n − 1: a character cut at the end is taken off)
    while (k > 0) {
        size_t j = k - 1;
        while (j > 0 && ((unsigned char)out[j] & 0xC0) == 0x80) j--;
        int l;
        fig_utf8_at(out, (int)k, (int)j, &l);
        if ((size_t)j + (size_t)l == k || (unsigned char)out[j] < 0x80) break;
        out[j] = 0; k = j;
    }
}

static void load_list(void)
{
    char *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!buf) return;
    if (fig_settings_get(&NOTES_APP, "nts.list", buf, 4096)) {
        cJSON *a = cJSON_Parse(buf), *o;
        cJSON_ArrayForEach(o, a) {
            if (N.count >= MAXN) break;
            const char *i = jstr(o, "i"), *t = jstr(o, "t"), *p = jstr(o, "p");
            if (!i || !t) continue;
            note_t *x = &N.n[N.count++];
            memset(x, 0, sizeof *x);
            snprintf(x->id, sizeof x->id, "%s", i); title_copy(x->title, sizeof x->title, t, -1); title_copy(x->prev, sizeof x->prev, p ? p : "", -1);
            x->at = (uint32_t)jnum(o, "a", 0); x->rev = (int)jnum(o, "r", 1); x->ro = jnum(o, "o", 0) != 0;
            if (cJSON_GetObjectItem(o, "w")) {
                x->pending = 1; x->ms100 = (uint16_t)jnum(o, "w", 0); x->st = (uint8_t)jnum(o, "s", 0);
                const char *m = jstr(o, "m");
                x->msg = m ? strtoull(m, NULL, 16) : 0;
                if ((x->st == ST_QUEUED || x->st == ST_SAVING) && !fig_link_pending(&NOTES_APP, x->msg)) x->st = ST_DELIVERED;   // its event came and went
            }
        }
        cJSON_Delete(a);
    }
    heap_caps_free(buf);
}

static note_t *note_by_id(const char *id) { for (int i = 0; i < N.count; i++) if (!strcmp(N.n[i].id, id)) return &N.n[i]; return NULL; }
static void note_remove(note_t *x)
{
    int i = (int)(x - N.n);
    memmove(&N.n[i], &N.n[i + 1], sizeof N.n[0] * (size_t)(N.count - i - 1));
    N.count--;
}

// ----- Link: the status, the list -----

static void take_status(const void *body, int len)
{
    cJSON *j = cJSON_ParseWithLength(body, (size_t)len);
    if (!j) return;
    const char *w = jstr(j, "where"), *fo = jstr(j, "folder"), *tr = jstr(j, "transcriber"), *cl = jstr(j, "cleaner");
    if (w) { snprintf(N.where, sizeof N.where, "%s", w); fig_settings_set(&NOTES_APP, "nts.where", N.where); }
    if (fo) { snprintf(N.folder, sizeof N.folder, "%s", fo); fig_settings_set(&NOTES_APP, "nts.folder", N.folder); }
    snprintf(N.transcriber, sizeof N.transcriber, "%s", tr ? tr : "");
    snprintf(N.cleaner, sizeof N.cleaner, "%s", cl ? cl : "");
    const cJSON *nd = cJSON_GetObjectItem(j, "needs");
    const char *p = jstr(nd, "pane"), *m = jstr(nd, "message");
    snprintf(N.needPane, sizeof N.needPane, "%s", p ? p : "");
    snprintf(N.needMsg, sizeof N.needMsg, "%s", m ? m : "");
    cJSON_Delete(j);
    N.ver++;
}
static void got_status(int status, const fig_link_msg_t *r, void *ctx) { (void)ctx; N.statusReq = 0; if (status == FIG_OK && r) take_status(r->body, r->len); }
static void ask_status(void)
{
    if (N.statusReq || !reachable()) return;
    N.statusAt = fig_now();
    int id = fig_link_request(&NOTES_APP, "status", "{}", 2, &(fig_link_req_t){ .host = host_id(), .timeout_ms = 3000 }, got_status, NULL);
    N.statusReq = id > 0 ? id : 0;
}

static void ask_list(int from);
static void got_list(int status, const fig_link_msg_t *r, void *ctx)
{
    (void)ctx;
    N.listReq = 0;
    if (status != FIG_OK || !r) { ESP_LOGW(TAG, "note/list: %d", status); return; }
    cJSON *j = cJSON_ParseWithLength(r->body, (size_t)r->len), *o;
    if (!j) return;
    cJSON_ArrayForEach(o, cJSON_GetObjectItem(j, "notes")) {
        if (N.ntmp >= MAXN) break;
        const char *i = jstr(o, "id"), *t = jstr(o, "title"), *p = jstr(o, "preview");
        if (!i) continue;
        note_t *x = &N.tmp[N.ntmp++];
        memset(x, 0, sizeof *x);
        snprintf(x->id, sizeof x->id, "%s", i); title_copy(x->title, sizeof x->title, t ? t : "", -1);
        title_copy(x->prev, sizeof x->prev, p ? p : "", -1);
        x->at = (uint32_t)jnum(o, "at", 0); x->rev = (int)jnum(o, "rev", 1);
        x->ro = cJSON_IsTrue(cJSON_GetObjectItem(o, "ro")); x->later = cJSON_IsTrue(cJSON_GetObjectItem(o, "later"));
    }
    const cJSON *next = cJSON_GetObjectItem(j, "next");
    int nx = cJSON_IsNumber(next) ? next->valueint : -1;
    cJSON_Delete(j);
    if (nx > 0 && N.ntmp < MAXN) { ask_list(nx); return; }
    // the Quick notes the Mac hasn't written up stay on top; the rest is the Mac's list
    int keep = 0;
    note_t *pend = heap_caps_malloc(sizeof(note_t) * MAXN, MALLOC_CAP_SPIRAM);
    if (!pend) return;
    for (int i = 0; i < N.count; i++) {
        if (!N.n[i].pending) continue;
        bool listed = false;
        for (int k = 0; k < N.ntmp; k++) if (!strcmp(N.tmp[k].id, N.n[i].id)) listed = true;
        if (!listed) pend[keep++] = N.n[i];
    }
    N.count = 0;
    for (int i = 0; i < keep && N.count < MAXN; i++) N.n[N.count++] = pend[i];
    for (int k = 0; k < N.ntmp && N.count < MAXN; k++) N.n[N.count++] = N.tmp[k];
    heap_caps_free(pend);
    save_list();
    N.ver++;
    ESP_LOGI(TAG, "note/list: %d notes", N.count);
}
static void ask_list(int from)
{
    if (!reachable() || (from == 0 && N.listReq)) return;
    if (from == 0) N.ntmp = 0;
    char body[32];
    int n = snprintf(body, sizeof body, "{\"from\":%d}", from);
    N.listAt = fig_now();
    int id = fig_link_request(&NOTES_APP, "note/list", body, n, &(fig_link_req_t){ .host = host_id(), .timeout_ms = 5000 }, got_list, NULL);
    N.listReq = id > 0 ? id : 0;
}

// ----- Quick note: its blind is the recording -----

static bool add_voice_wav(const uint8_t *wav, size_t sz, uint32_t ms)
{
    if (N.count == MAXN) N.count--;
    memmove(&N.n[1], &N.n[0], sizeof N.n[0] * (size_t)N.count);
    N.count++;
    note_t *x = &N.n[0];
    memset(x, 0, sizeof *x);
    static unsigned seq;                 // the note's id: when it was made (the Mac sorts by it), and a count for two in a second
    seq = (seq + 1) & 0xF;
    if (wall()) snprintf(x->id, sizeof x->id, "n%08x%x", (unsigned)wall(), seq);
    else snprintf(x->id, sizeof x->id, "n%08x", (unsigned)esp_random());
    x->at = wall(); x->pending = 1; x->ms100 = (uint16_t)(ms / 100); x->rev = 1;
    char meta[160];
    int ml = snprintf(meta, sizeof meta, "{\"id\":\"%s\",\"at\":%u,\"ms\":%u,\"rate\":%d,\"codec\":\"ima-adpcm\"}", x->id, (unsigned)x->at, (unsigned)ms, FIG_MIC_RATE);
    fig_err_t r = fig_link_send_file(&NOTES_APP, "note/voice", meta, ml, wav, (int)sz,
                                     &(fig_link_send_t){ .host = host_id(), .flags = FIG_LINK_QUEUE, .ttl_s = FIG_LINK_NO_EXPIRY }, &x->msg);
    if (r != FIG_OK) {
        ESP_LOGW(TAG, "voice note not queued: %d", r);
        memmove(&N.n[0], &N.n[1], sizeof N.n[0] * (size_t)(N.count - 1));
        N.count--;
        return false;
    }
    x->st = ST_SAVING;
    save_list();
    N.ver++;
    shownVer = -1;                       // (the list back at its top: the new note there)
    ESP_LOGI(TAG, "voice note %s queued: %.1f s, %u bytes", x->id, ms / 1000.0f, (unsigned)sz);
    return true;
}

static uint8_t *encode(const int16_t *pcm, size_t n, size_t *sz)
{
    *sz = adpcm_wav_size(n);
    uint8_t *wav = heap_caps_malloc(*sz, MALLOC_CAP_SPIRAM);
    if (wav) adpcm_wav(pcm, n, FIG_MIC_RATE, wav);
    return wav;
}

static void undo_drop(void)
{
    if (!N.undoWav) return;
    bool ok = add_voice_wav(N.undoWav, N.undoLen, N.undoMs);
    heap_caps_free(N.undoWav); N.undoWav = NULL;
    fig_sfx(ok ? FIG_SFX_SUCCESS : FIG_SFX_FAILURE);
    N.toast.s[0] = 0;
}

static void mic_allowed(bool allowed, void *ctx)
{
    (void)ctx;
    N.ver++;
    if (allowed && fig_nav_top() == &MAIN && state() == S_READY) fig_top_bar_open(bar_now(), 0);   // now: record
}

static void quick_opened(void)
{
    N.drop = false; N.recording = false;
    memset(N.level, 0, sizeof N.level);
    if (fig_permission(&NOTES_APP, FIG_PERM_MIC) != FIG_PERM_ALLOWED) {
        if (fig_permission(&NOTES_APP, FIG_PERM_MIC) == FIG_PERM_DENIED) toast("Microphone off in Settings › Apps", 2.5, NULL);
        else fig_permission_request(&NOTES_APP, FIG_PERM_MIC, mic_allowed, NULL);
        fig_menu_close();
        return;
    }
    fig_sfx(FIG_SFX_START);
    if (!fig_mic_start(&NOTES_APP)) { toast("The microphone is busy", 2, NULL); fig_menu_close(); return; }
    N.recording = true;
}

/// Every way the blind goes back up: the recording is saved, unless × dropped it (kept 4 s for Undo).
static void quick_closed(void)
{
    if (!N.recording) return;
    N.recording = false;
    size_t n = 0;
    const int16_t *pcm = fig_mic_stop(&NOTES_APP, &n);
    bool speech = pcm && fig_mic_speech();
    uint32_t ms = (uint32_t)(n * 1000 / FIG_MIC_RATE);
    if (N.drop) {
        N.drop = false;
        heap_caps_free(N.undoWav); N.undoWav = NULL;
        if (speech) { N.undoWav = encode(pcm, n, &N.undoLen); N.undoMs = ms; N.undoUntil = fig_now() + 4; }
        fig_sfx(FIG_SFX_FAILURE);
        toast(speech && N.undoWav ? "Deleted · Undo" : "Deleted", 4, speech && N.undoWav ? undo_drop : NULL);
        return;
    }
    if (!speech) { fig_sfx(FIG_SFX_FAILURE); toast("Nothing recorded", 2, NULL); return; }
    size_t sz;
    uint8_t *wav = encode(pcm, n, &sz);
    bool ok = wav && add_voice_wav(wav, sz, ms);
    heap_caps_free(wav);
    fig_sfx(ok ? FIG_SFX_SUCCESS : FIG_SFX_FAILURE);
    if (!ok) toast("Not saved: storage full", 2.5, NULL);
}

static void quick_draw(const fig_xf_t *f, float a)
{
    if (!Np) return;
    const fig_theme_t *th = fig_theme();
    float k = a, dy = (1 - a) * -40;
    fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, 0, dy });
    fig_circle(&g, CAP_X, CAP_Y, CAP_R, th->surfaceContainerHigh, k);
    fig_icon(&g, FIG_ICON_CLOSE, CAP_X, CAP_Y, 34, th->onSurface, k);
    fig_circle(&g, CAP_OK, CAP_Y, CAP_R, th->primary, k);
    fig_icon(&g, FIG_ICON_CHECK, CAP_OK, CAP_Y, FIG_ICON_SIZE_M, th->onPrimary, k);
    float s = N.recording ? fig_mic_seconds() : 0;
    char t[16];
    snprintf(t, sizeof t, "%d:%02d", (int)s / 60, (int)s % 60);
    fig_text_mid(&FIG_TYPE_NUMERAL_LARGE, t, &g, C, 262, th->onSurface, k);
    if (s >= 20) fig_text_c(&FIG_TYPE_BODY_SMALL, "of 0:30", &g, C, 312, th->onSurfaceVariant, k);   // the mic service's limit
}
/// The level: nine bars, the newest in the middle (the blind's moving part: only its box is sent)
static void quick_moving(const fig_xf_t *f, float a)
{
    if (!Np) return;
    const fig_theme_t *th = fig_theme();
    fig_xf_t g = fig_xf_in(f, (fig_xf_t){ 1, 0, (1 - a) * -40 });
    for (int i = 0; i < 9; i++) {
        float lv = N.level[(N.li - 1 - abs(i - 4) * 2 + 2 * LEVELS) % LEVELS];
        float hh = 10 + lv * 46;
        fig_rrect(&g, C - 56 + i * 14 - 3, CAP_Y - hh / 2, 6, hh, FIG_RADIUS_FULL(6), th->onSurface, a * (N.recording ? 1 : 0.5f));
    }
}
static bool quick_box(int b[4]) { b[0] = 168; b[1] = (int)CAP_Y - 30; b[2] = 298; b[3] = (int)CAP_Y + 30; return Np && N.recording; }
static void quick_tap(float x, float y)
{
    if (hypotf(x - CAP_X, y - CAP_Y) < 48) { N.drop = true; fig_menu_close(); return; }   // ×: deleted (Undo for 4 s)
    if (hypotf(x - CAP_OK, y - CAP_Y) < 48) { fig_sfx(FIG_SFX_CLICK); fig_menu_close(); }   // ✓: saved (as every close)
}
static const fig_blind_tool_t QUICK_TOOL = { .height = BLIND_E, .opened = quick_opened,
    .closed = quick_closed, .draw = quick_draw, .draw_moving = quick_moving, .moving_box = quick_box, .tap = quick_tap };
static const fig_menu_t QUICK = { .app = &NOTES_APP, .title = "Quick note", .tool = &QUICK_TOOL };

static const fig_top_bar_t *bar_now(void)
{
    static fig_top_bar_t b;
    b = (fig_top_bar_t){ .n = 1, .slot = {
        { .kind = FIG_SLOT_BLIND, .icon = FIG_ICON_MIC, .label = "Quick note", .a11y = "Quick note", .menu = &QUICK, .height = (int16_t)BLIND_E } } };
    return &b;
}

// ----- the list screen -----

enum { R_NEED = -5, R_OPEN = -6, R_EMPTY = -4, R_SPACER = -8, R_SETTINGS = -9, R_LINK = -10 };
static int8_t *rowKind;                  // FIG_LIST_MAX: a row's note index, or R_*
static fig_button_t openBtn;

static void note_row(const note_t *x, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    const fig_theme_t *th = fig_theme();
    fig_rrect(f, 0, 0, w, h, r, th->surfaceContainer, a);
    if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
    float tx = 30, right = w - 30;
    char t[16], title[64], prev[100];
    if (x->pending) {
        fig_icon(f, FIG_ICON_MIC, 46, h / 2, 30, th->tertiary, a);
        tx = 80;
        snprintf(title, sizeof title, "Voice note \xC2\xB7 %d:%02d", (x->ms100 + 5) / 10 / 60, (x->ms100 + 5) / 10 % 60);
        snprintf(prev, sizeof prev, "%s", x->st == ST_SAVING ? "Saving" : x->st == ST_QUEUED && !reachable() ? "Saved here, waiting for your Mac" : "Transcribing on Mac");
        t[0] = 0;
    } else {
        snprintf(title, sizeof title, "%s", x->title[0] ? x->title : "Untitled");
        snprintf(prev, sizeof prev, "%s", x->prev);
        when(x->at, t, sizeof t);
    }
    float tw = 0;
    if (t[0]) {
        const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_BODY_SMALL, t, 0, 1, FIG_TEXT_LEFT);
        if (tl) { tw = tl->box_w; fig_layer(tl, f, right - tw, 26, th->onSurfaceVariant, a); }
    }
    const fig_text_layer_t *ll = fig_text_layer(&FIG_TYPE_TITLE_SMALL, title, right - (tw ? tw + 10 : 0) - tx, 1, FIG_TEXT_LEFT);
    if (ll) fig_layer(ll, f, tx, 20, th->onSurface, a);
    float px = tx;
    if (x->ro) { fig_icon(f, FIG_ICON_LAPTOP, tx + 13, 76, FIG_ICON_SIZE_S, th->onSurfaceVariant, a); px += 34; }
    if (prev[0]) {
        const fig_text_layer_t *pl = fig_text_layer(&FIG_TYPE_BODY_SMALL, prev, right - px, 1, FIG_TEXT_LEFT);
        if (pl) fig_layer(pl, f, px, 62, x->pending ? th->tertiary : th->onSurfaceVariant, a);
    }
}

static void item(fig_list_t *l, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)l;
    const fig_theme_t *th = fig_theme();
    int k = rowKind[i];
    // under the Quick note blind only the strip below it shows: rows it covers aren't drawn (it's opaque; the 35 % dim
    // over the whole list would be a translucent full-screen fill held for as long as you talk)
    if (a < 0.99f && fig_menu_up() && FIG_Y(f, h) < BLIND_E - 4) return;
    if (k >= 0) { note_row(&N.n[k], f, a, w, h, r, pressed); return; }
    if (k == R_SPACER) return;
    if (k == R_LINK) { fig_link_status_card(f, a, &N.ls, w, h, r, pressed); return; }
    if (k == R_EMPTY) {
        fig_text_c(&FIG_TYPE_TITLE_MEDIUM, "No notes yet", f, w / 2, 8, th->onSurface, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_SMALL, "Tap Quick note and talk. Notes in Apple Notes \xE2\x80\xBA figOS show up here too.", w - 80, 4, FIG_TEXT_CENTER),
                  f, 40, 56, th->onSurfaceVariant, a);
        return;
    }
    if (k == R_SETTINGS) {                                   // set apart: a tonal chip
        fig_rrect(f, 0, 0, w, h, r, th->surfaceContainerLow, a);
        if (pressed) fig_rrect(f, 0, 0, w, h, r, th->onSurface, a * FIG_STATE_PRESSED);
        fig_icon(f, FIG_ICON_SETTINGS, 46, h / 2, 30, th->onSurface, a);
        fig_text_mid(&FIG_TYPE_LABEL_MEDIUM, "Settings", f, 78 + fig_text_width(&FIG_TYPE_LABEL_MEDIUM, "Settings") / 2, h / 2, th->onSurface, a);
        return;
    }
    if (k == R_NEED) {                                       // what the Mac needs, on a warning card
        fig_rrect(f, 0, 0, w, h, r, th->warningContainer, a);
        fig_text(&FIG_TYPE_TITLE_SMALL, "Notes can't save yet", f, FIG_PAD_SCREEN, FIG_PAD_SCREEN, th->onWarningContainer, a);
        fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, N.needMsg, w - 2 * FIG_PAD_SCREEN, 4, FIG_TEXT_LEFT), f, FIG_PAD_SCREEN, FIG_PAD_SCREEN + 36 + FIG_SPACE_XXS,
                  th->onWarningContainer, a);
        return;
    }
    if (k == R_OPEN) fig_button_draw(f, a, &openBtn, 0, 0, w, h, r, 1, pressed);
}

static bool shown(const note_t *x) { return N.showMac || !x->ro; }

static void rows_build(void)
{
    if (!L) L = fig_list_alloc();
    if (!rowKind) rowKind = heap_caps_calloc(FIG_LIST_MAX, 1, MALLOC_CAP_SPIRAM);
    if (!L || !rowKind) return;
    L->draw = item;
    int i = 0, notes = 0;
    bool card = fig_link_status_problem(&N.ls), hadCard = L->n > 0 && rowKind[0] == R_LINK;
    if (card) {                                         // what's wrong with the Mac, and its fix: a tap
        rowKind[i] = R_LINK; L->w[i] = 414; L->r0[i] = 36; L->h[i] = (int16_t)fig_link_status_card_h(&N.ls, 414);
        i++;
    }
    if (N.needPane[0]) {
        rowKind[i] = R_NEED; L->w[i] = 414; L->r0[i] = 36;
        const fig_text_layer_t *t = fig_text_layer(&FIG_TYPE_BODY_MEDIUM, N.needMsg, 414 - 2 * FIG_PAD_SCREEN, 4, FIG_TEXT_LEFT);
        L->h[i] = (int16_t)(FIG_PAD_SCREEN + 36 + FIG_SPACE_XXS + (t ? t->box_h : 60) + FIG_PAD_SCREEN);
        i++;
        rowKind[i] = R_OPEN;
        openBtn = (fig_button_t){ .icon = FIG_ICON_OPEN_IN_NEW, .label = "Open on Mac", .sub = N.settingsReq ? "Opening…" : NULL, .kind = FIG_BTN_FILLED };
        L->w[i] = 414; L->r0[i] = 52; L->h[i] = (int16_t)fig_button_height(&openBtn, 414);
        i++;
    }
    for (int k = 0; k < N.count && i < FIG_LIST_MAX - 3; k++) {
        if (!shown(&N.n[k])) continue;
        rowKind[i] = (int8_t)k; L->w[i] = 414; L->r0[i] = ROW_H / 2; L->h[i] = ROW_H;
        i++; notes++;
    }
    if (!notes) { rowKind[i] = R_EMPTY; L->w[i] = 414; L->r0[i] = 0; L->h[i] = 170; i++; }
    rowKind[i] = R_SPACER; L->w[i] = 320; L->r0[i] = 0; L->h[i] = 8; i++;
    rowKind[i] = R_SETTINGS; L->w[i] = SET_W; L->r0[i] = SET_H / 2; L->h[i] = SET_H; i++;
    L->n = i;
    bool keep = shownVer >= 0 && L->sl.anchor < L->n && card == hadCard;   // the card came or went: back to the top, where it is
    int anchor = L->sl.anchor; float edge = L->sl.anchor_edge; bool up = L->sl.anchor_up;
    fig_list_reset(L, 100, 72, false);
    if (keep) { L->sl.anchor = anchor; L->sl.anchor_edge = edge; L->sl.anchor_up = up; }
    shownVer = N.ver;
}

static void permission_back(bool allowed, void *ctx) { (void)ctx; if (allowed) fig_link_retry(&NOTES_APP); N.ver++; }

static void main_enter(void) { shownVer = -1; if (Np && reachable()) ask_list(0); }
static void main_step(float dt)
{
    if (!Np) return;
    bool reach = reachable();
    if (reach && !N.wasReach) { ask_status(); ask_list(0); }        // a new session: the list, where notes go, what the Mac needs
    if (reach && N.needPane[0] && !N.statusReq && fig_now() - N.statusAt > 5) ask_status();
    if (reach && !N.listReq && fig_now() - N.listAt > 60) ask_list(0);   // (and every minute while the list shows)
    N.wasReach = reach;
    // the Link's state twice a second; a change in what it says rebuilds the rows (its card comes and goes)
    if (fig_now() - N.lsAt > 0.5) {
        N.lsAt = fig_now();
        fig_link_status(&NOTES_APP, host_id(), &N.ls);
        uint32_t sig = fig_link_status_problem(&N.ls) ? fig_link_status_sig(&N.ls) : 0;
        if (sig != N.lsSig) { N.lsSig = sig; N.ver++; }
    }
    if (state() == S_READY) {
        if (N.ver != shownVer) rows_build();
        if (L) fig_list_step(L, dt);
    }
}

static void empty(const fig_xf_t *f, float a, int icon, const char *title, const char *body)
{
    const fig_theme_t *th = fig_theme();
    fig_circle(f, C, 136, 36, th->primaryContainer, a);
    fig_icon(f, icon, C, 136, 40, th->onPrimaryContainer, a);
    fig_text_c(&FIG_TYPE_TITLE_MEDIUM, title, f, C, 196, th->onSurface, a);
    fig_layer(fig_text_layer(&FIG_TYPE_BODY_MEDIUM, body, 340, 4, FIG_TEXT_CENTER), f, C - 170, 238, th->onSurfaceVariant, a);
}

static void draw_toast(const fig_xf_t *f, float a)
{
    if (!toast_on()) return;
    const fig_theme_t *th = fig_theme();
    double age = fig_now() - N.toast.t0;
    float ta = (float)fmin(1, fmin(age / 0.15, (N.toast.dur - age) / 0.3));
    const fig_text_layer_t *tl = fig_text_layer(&FIG_TYPE_BODY_SMALL, N.toast.s, 250, 2, FIG_TEXT_CENTER);
    if (!tl) return;
    float w = tl->box_w + 56, h = tl->box_h + 24, y = TOAST_BOTTOM - h;
    fig_scrim(f, a * ta, y + h / 2, y - 40);                       // what's under it fades out, so no row reads through
    fig_rrect(f, C - w / 2, y, w, h, fminf(28, h / 2), th->surfaceContainerHigh, a * ta);
    fig_layer(tl, f, C - tl->box_w / 2, y + 12, th->onSurface, a * ta);
}
static bool toast_hit(float x, float y) { return toast_on() && N.toast.act && y > TOAST_BOTTOM - 96 && y < TOAST_BOTTOM + 10 && fabsf(x - C) < 150; }

static void main_draw(const fig_xf_t *f, float a)
{
    if (!Np) return;
    state_t s = state();
    if (s == S_NO_HOST) { empty(f, a, FIG_ICON_LAPTOP, "Notes on your Mac", "Run the Notes host on your Mac, then pair it."); return; }
    if (s == S_DENIED) { empty(f, a, FIG_ICON_LOCK, "Not allowed yet", "Let the Notes host reach Notes in Connected devices."); return; }
    if (L && shownVer >= 0) fig_list_draw(L, f, a);
    draw_toast(f, a);
}

static void main_press(float x, float y, bool down) { if (state() == S_READY && L && !(down && toast_hit(x, y))) fig_list_press(L, x, y, down); }

static void open_note(int k);
static void opened_settings(int status, const fig_link_msg_t *r, void *ctx)
{
    (void)r; (void)ctx;
    N.settingsReq = 0; N.ver++;
    if (status == FIG_OK) { fig_sfx(FIG_SFX_SUCCESS); fig_confirm_show(true, "Opened on Mac", &NOTES_APP); }
    else { fig_sfx(FIG_SFX_FAILURE); fig_confirm_show(false, "Not opened", &NOTES_APP); }
}
static void open_on_mac(void)
{
    if (N.settingsReq) return;
    char body[48];
    int n = snprintf(body, sizeof body, "{\"pane\":\"%s\"}", N.needPane);
    int id = fig_link_request(&NOTES_APP, "settings", body, n, &(fig_link_req_t){ .host = host_id(), .timeout_ms = 3000 }, opened_settings, NULL);
    if (id < 0) { fig_sfx(FIG_SFX_FAILURE); fig_confirm_show(false, "Not opened", &NOTES_APP); return; }   // as when it fails later
    fig_sfx(FIG_SFX_CLICK);
    N.settingsReq = id; N.ver++;
}

static void main_tap(float x, float y)
{
    if (state() != S_READY || !L) return;
    if (toast_hit(x, y)) { void (*act)(void) = N.toast.act; N.toast.act = NULL; act(); return; }
    int i = fig_list_hit(L, x, y);
    if (i < 0 || i >= L->n) return;
    int k = rowKind[i];
    if (k >= 0) open_note(k);
    else if (k == R_SETTINGS) { fig_sfx(FIG_SFX_CLICK); fig_nav_push(&SETTINGS, FIG_ENTER_PUSH); }
    else if (k == R_OPEN) open_on_mac();
    else if (k == R_LINK && N.ls.action) { fig_sfx(FIG_SFX_CLICK); fig_link_status_act(&NOTES_APP, &N.ls, permission_back, NULL); N.lsAt = 0; }
}

static bool main_drag(int p, int axis, float dx, float dy, float v)
{
    (void)dx; (void)v;
    return state() == S_READY && L ? fig_list_drag(L, p, axis, dy) : false;
}

static const char *main_edge(int *icon, bool *tonal)
{
    *icon = -1; *tonal = false;
    switch (state()) {
    case S_NO_HOST: return "Pair";
    case S_DENIED: return "Allow";
    default: return NULL;
    }
}
static void main_edge_tap(void) { fig_link_request_permission(&NOTES_APP, permission_back, NULL); }
static const fig_top_bar_t *main_bar(void) { return Np && state() == S_READY ? bar_now() : NULL; }

static const fig_screen_t MAIN = { .name = "notes", .app = &NOTES_APP, .enter = main_enter, .step = main_step, .draw = main_draw,
                                   .press = main_press, .tap = main_tap, .drag = main_drag, .edge_action = main_edge, .edge_tap = main_edge_tap,
                                   .top_bar = main_bar };

// ----- the note: the text view -----

static void flush_edit(void);

static void got_note(int status, const fig_link_msg_t *r, void *ctx);
static void ask_note(int from)
{
    char body[64];
    int n = snprintf(body, sizeof body, "{\"id\":\"%s\",\"from\":%d}", N.o.id, from);
    int id = fig_link_request(&NOTES_APP, "note/get", body, n, &(fig_link_req_t){ .host = host_id(), .timeout_ms = 5000 }, got_note, NULL);
    N.o.getReq = id > 0 ? id : 0;
}

static void set_meta(uint32_t at, bool ro)
{
    char t[16];
    when(at, t, sizeof t);
    snprintf(N.o.meta, sizeof N.o.meta, "%s%s%s", t, ro && t[0] ? " \xC2\xB7 " : "", ro ? "Made on the Mac" : "");
    if (TV) TV->meta = N.o.meta;
}

/// The note's whole text came (or the Mac's newer version): it is what the edits are made against now.
static void dict_drop(void);
static void note_loaded(const char *text, int n, int rev)
{
    if (!TV) return;
    if (N.dict) { dict_drop(); toast("The note changed: say it again", 2, NULL); }   // (its pill goes with the old text)
    fig_textview_set(TV, text, n);
    TV->editable = !N.o.ro;
    if (N.base && n <= FIG_TEXT_MAX) { memcpy(N.base, text, (size_t)n); N.baseLen = n; }
    N.o.rev = rev; N.o.loaded = true; N.o.dirty = false;
}

static void got_note(int status, const fig_link_msg_t *r, void *ctx)
{
    (void)ctx;
    N.o.getReq = 0;
    if (!fig_nav_on_stack(&NOTE)) return;
    if (status != FIG_OK || !r) {
        toast(status == FIG_ERR_REMOTE ? "Not on your Mac any more" : "Your Mac isn't answering", 2.5, NULL);
        if (status == FIG_ERR_REMOTE) N.o.gone = true;              // (asked again only when it may have changed: 10 s)
        N.o.retryAt = fig_now() + 10;
        return;
    }
    cJSON *j = cJSON_ParseWithLength(r->body, (size_t)r->len);
    if (!j) return;
    const char *id = jstr(j, "id"), *text = jstr(j, "text");
    int from = (int)jnum(j, "from", 0), rev = (int)jnum(j, "rev", 0);
    bool more = cJSON_IsTrue(cJSON_GetObjectItem(j, "more"));
    if (id && text && !strcmp(id, N.o.id) && N.o.buf) {
        int tl = (int)strlen(text);
        if (from == 0) N.o.got = 0;
        bool whole = true;
        if (from == N.o.got && N.o.got + tl <= FIG_TEXT_MAX && memchr(text, 0, (size_t)tl) == NULL) { memcpy(N.o.buf + N.o.got, text, (size_t)tl); N.o.got += tl; }
        else { whole = false; more = false; }                          // (out of order, or too long for the device)
        N.o.ro = cJSON_IsTrue(cJSON_GetObjectItem(j, "ro"));
        if (more) ask_note(N.o.got);
        else if (whole) note_loaded(N.o.buf, N.o.got, rev);
        else {                                                         // what came shows; editing it would edit a part
            fig_textview_set(TV, N.o.buf, N.o.got); TV->editable = false;
            toast(N.o.got + tl > FIG_TEXT_MAX ? "Too long to edit here" : "Opened in part: read only", 2.5, NULL);
        }
        ESP_LOGI(TAG, "note/get %s: %d bytes%s (rev %d)", id, N.o.got, more ? ", more" : "", rev);
    }
    cJSON_Delete(j);
}

static void tv_change(fig_textview_t *tv, const fig_text_op_t *op)
{
    (void)tv; (void)op;
    N.o.dirty = true;
    N.o.editT = fig_now();
}

static void readonly_tap(fig_textview_t *tv) { (void)tv; toast(N.o.loaded ? "Edit it on your Mac" : "Opening the note", 2, NULL); }

// dictation: hold (or tap) the mic; the words go in at the cursor or over the selection when the Mac sends them back
static void dict_allowed(bool allowed, void *ctx) { (void)ctx; if (allowed) toast("Now hold the mic to talk", 2, NULL); }
#define LIVE_CHUNK 3900                  // audio bytes in one note/dictate/audio (the host's LIVE_CHUNK_MAX)
#define LIVE_TIMEOUT_MS 8000            // and 1 s more for every 8 s said (the Mac transcribes it all)
static fig_err_t dict_file(const uint8_t *wav, size_t sz, const char *meta)
{
    uint64_t mid;
    return fig_link_send_file(&NOTES_APP, "note/dictate", meta, (int)strlen(meta), wav, (int)sz,
                              &(fig_link_send_t){ .host = host_id(), .flags = FIG_LINK_QUEUE, .ttl_s = 3600 }, &mid);
}
static void live_free(void)
{
    if (N.lv.rid) fig_link_cancel(N.lv.rid);
    heap_caps_free(N.lv.wav); heap_caps_free(N.lv.buf);
    cJSON_free(N.lv.meta); cJSON_free(N.lv.req);
    memset(&N.lv, 0, sizeof N.lv);
}
/// The live path didn't work (a send, the request's timeout, an error): the durable file, as when the Mac isn't there.
static void live_fail(const char *why, int code)
{
    ESP_LOGW(TAG, "live dictation d%u: %s (%d), %.0f ms after release: the file instead", (unsigned)N.lv.d, why, code, (fig_now() - N.dictT0) * 1000);
    if (N.dict == N.lv.d && N.lv.wav && N.lv.meta) {
        if (dict_file(N.lv.wav, N.lv.sz, N.lv.meta) != FIG_OK) {
            if (TV) fig_textview_unpend(TV, N.dict);
            N.dict = 0;
            toast("Not sent: storage full", 2, NULL);
        } else if (!reachable() && TV) { N.dictWaitingMac = true; fig_textview_pending_wait(TV, N.dict, "Waiting for your Mac"); }
    }
    N.lv.rid = 0;
    live_free();
}
static void apply_dictated(cJSON *j, const char *how);
static void got_live(int status, const fig_link_msg_t *r, void *ctx)
{
    uint32_t d = (uint32_t)(uintptr_t)ctx;
    if (!Np || !N.lv.on || N.lv.d != d) return;                     // (dropped: the note was left)
    N.lv.rid = 0;
    cJSON *j = status == FIG_OK && r ? cJSON_ParseWithLength(r->body, (size_t)r->len) : NULL;
    if (!j) { live_fail(status == FIG_OK ? "a reply that isn't JSON" : status == FIG_ERR_TIMEOUT ? "no reply in time" : "the host said no", status); return; }
    apply_dictated(j, "live");
    cJSON_Delete(j);
    live_free();
}
/// The clip's live messages, as many as the transport takes now (the rest on the next frames), then the request.
static void live_pump(void)
{
    if (!N.lv.on || N.lv.rid) return;
    if (N.dict != N.lv.d) { live_free(); return; }
    while (N.lv.at < N.lv.sz) {
        int hl = snprintf((char *)N.lv.buf, 48, "{\"d\":\"d%u\",\"at\":%u}\n", (unsigned)N.lv.d, (unsigned)N.lv.at);
        size_t k = N.lv.sz - N.lv.at < LIVE_CHUNK ? N.lv.sz - N.lv.at : LIVE_CHUNK;
        memcpy(N.lv.buf + hl, N.lv.wav + N.lv.at, k);
        fig_err_t r = fig_link_send(&NOTES_APP, "note/dictate/audio", N.lv.buf, hl + (int)k,
                                    &(fig_link_send_t){ .host = host_id(), .flags = FIG_LINK_NOW }, NULL);
        if (r == FIG_ERR_BUSY && fig_now() - N.lv.prog < 3) return; // backed up: the rest next frame (3 s with none taken: the file)
        if (r != FIG_OK) { live_fail("audio not sent", r); return; }
        N.lv.at += k;
        N.lv.prog = fig_now();
    }
    int id = fig_link_request(&NOTES_APP, "note/dictate/live", N.lv.req, (int)strlen(N.lv.req), &(fig_link_req_t){ .host = host_id(), .timeout_ms = LIVE_TIMEOUT_MS + (int)(N.lv.sz / 64) }, got_live, (void *)(uintptr_t)N.lv.d);
    if (id == FIG_ERR_BUSY && fig_now() - N.lv.prog < 3) return;
    if (id < 0) { live_fail("request not sent", id); return; }
    N.lv.rid = id;
}
static void send_dictation(const int16_t *pcm, size_t n)
{
    char before[201], after[121];
    fig_textview_context(TV, before, sizeof before, after, sizeof after);
    size_t sz;
    uint8_t *wav = encode(pcm, n, &sz);
    cJSON *o = cJSON_CreateObject();
    char d[16];
    snprintf(d, sizeof d, "d%u", (unsigned)N.dict);
    cJSON_AddStringToObject(o, "id", N.o.id); cJSON_AddStringToObject(o, "d", d);
    cJSON_AddNumberToObject(o, "ms", (double)(n * 1000 / FIG_MIC_RATE));
    cJSON_AddStringToObject(o, "before", before); cJSON_AddStringToObject(o, "after", after);
    if (N.dictSel[0]) cJSON_AddStringToObject(o, "sel", N.dictSel);
    char *meta = cJSON_PrintUnformatted(o);
    cJSON_AddNumberToObject(o, "bytes", (double)sz);
    char *req = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    bool live = wav && meta && req && fig_link_has(&NOTES_APP, "notes.dictate.live") && reachable();
    uint8_t *buf = live ? heap_caps_malloc(48 + LIVE_CHUNK, MALLOC_CAP_SPIRAM) : NULL;
    if (live && !buf) live = false;
    if (live) {
        if (N.lv.on) live_free();
        N.lv.on = true; N.lv.d = N.dict; N.lv.wav = wav; N.lv.sz = sz; N.lv.at = 0; N.lv.meta = meta; N.lv.req = req; N.lv.buf = buf; N.lv.rid = 0; N.lv.prog = fig_now();
        N.dictWaitingMac = false;
        fig_textview_pending_wait(TV, N.dict, NULL);
        ESP_LOGI(TAG, "note/dictate %s into %s: %.1f s, %u bytes, live", d, N.o.id, n / (float)FIG_MIC_RATE, (unsigned)sz);
        live_pump();
        return;
    }
    fig_err_t r = wav && meta ? dict_file(wav, sz, meta) : FIG_ERR_FULL;
    cJSON_free(meta); cJSON_free(req);
    heap_caps_free(wav);
    if (r != FIG_OK) { fig_textview_unpend(TV, N.dict); N.dict = 0; toast("Not sent: storage full", 2, NULL); return; }
    N.dictWaitingMac = !reachable();
    fig_textview_pending_wait(TV, N.dict, N.dictWaitingMac ? "Waiting for your Mac" : NULL);
    ESP_LOGI(TAG, "note/dictate %s into %s: %.1f s, %u bytes, as a file", d, N.o.id, n / (float)FIG_MIC_RATE, (unsigned)sz);
}

/// The dictation in flight goes: the mic stopped if it still listens, the pill removed.
static void dict_drop(void)
{
    if (N.lv.on) live_free();
    if (!N.dict) return;
    bool l = false;
    if (TV && fig_textview_pending_id(TV, &l) == N.dict) { if (l) { size_t n; fig_mic_stop(&NOTES_APP, &n); } fig_textview_unpend(TV, N.dict); }
    else if (fig_mic_live()) { size_t n; fig_mic_stop(&NOTES_APP, &n); }
    N.dict = 0;
}

static void tv_mic(fig_textview_t *tv, int ev)
{
    if (ev == FIG_TV_MIC_START) {
        if (N.dict) { bool l; if (fig_textview_pending_id(tv, &l) == N.dict) return; N.dict = 0; }   // (its pill went: a new one)
        if (fig_permission(&NOTES_APP, FIG_PERM_MIC) != FIG_PERM_ALLOWED) {
            if (fig_permission(&NOTES_APP, FIG_PERM_MIC) == FIG_PERM_DENIED) toast("Microphone off in Settings › Apps", 2.5, NULL);
            else fig_permission_request(&NOTES_APP, FIG_PERM_MIC, dict_allowed, NULL);
            return;
        }
        fig_sfx(FIG_SFX_START);
        if (!fig_mic_start(&NOTES_APP)) { toast("The microphone is busy", 2, NULL); return; }
        char seq[12] = "";
        fig_settings_get(&NOTES_APP, "nts.dseq", seq, sizeof seq);
        N.dict = (uint32_t)strtoul(seq, NULL, 10) + 1;
        N.dictSel[0] = 0;                                            // the words it will replace (meta "sel")
        if (fig_textview_state(tv) == FIG_TV_SELECTION) {
            int a = 0, b = 0, tn = 0;
            fig_textview_range(tv, &a, &b);
            const char *t = fig_textview_text(tv, &tn);
            if (a > b) { int x = a; a = b; b = x; }
            if (t && a >= 0 && b <= tn && b > a) {
                int k = b - a > 200 ? 200 : b - a;
                while (k > 0 && k < b - a && ((uint8_t)t[a + k] & 0xC0) == 0x80) k--;   // (never half a character)
                memcpy(N.dictSel, t + a, (size_t)k); N.dictSel[k] = 0;
            }
        }
        snprintf(seq, sizeof seq, "%u", (unsigned)N.dict);
        fig_settings_set(&NOTES_APP, "nts.dseq", seq);
        if (!fig_textview_pending(tv, N.dict)) { size_t n; fig_mic_stop(&NOTES_APP, &n); N.dict = 0; }
        return;
    }
    if (!N.dict) return;
    bool listening;
    if (fig_textview_pending_id(tv, &listening) != N.dict || !listening) return;
    size_t n = 0;
    N.dictT0 = fig_now();
    const int16_t *pcm = fig_mic_stop(&NOTES_APP, &n);
    if (ev == FIG_TV_MIC_CANCEL) { fig_textview_unpend(tv, N.dict); N.dict = 0; fig_sfx(FIG_SFX_FAILURE); return; }
    if (!pcm || !fig_mic_speech()) { fig_textview_unpend(tv, N.dict); N.dict = 0; fig_sfx(FIG_SFX_FAILURE); toast("Didn't hear anything", 2, NULL); return; }
    fig_sfx(FIG_SFX_SUCCESS);
    send_dictation(pcm, n);
}

static void open_note(int k)
{
    note_t *x = &N.n[k];
    if (x->pending) { fig_sfx(FIG_SFX_CLICK); toast(x->st == ST_SAVING ? "Saving" : x->st == ST_QUEUED && !reachable() ? "Saved here, waiting for your Mac" : "Your Mac is writing it up", 2, NULL); return; }
    if (!TV) {
        TV = fig_textview_alloc(&NOTES_APP);
        if (!TV) return;
        TV->title_first_line = true; TV->on_change = tv_change; TV->on_mic = tv_mic; TV->on_readonly_tap = readonly_tap;
    }
    if (!N.o.buf) N.o.buf = heap_caps_malloc(FIG_TEXT_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!N.base) N.base = heap_caps_malloc(FIG_TEXT_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!N.o.buf || !N.base) return;
    fig_sfx(FIG_SFX_CLICK);
    memset(&N.o, 0, offsetof(typeof(N.o), buf));
    snprintf(N.o.id, sizeof N.o.id, "%s", x->id);
    N.o.ro = x->ro; N.o.at = x->at; N.o.rev = x->rev; N.o.got = 0;
    N.dict = 0;
    // what the list knows shows at once (read only until the whole text has come)
    char *t = N.o.buf;
    int n = snprintf(t, FIG_TEXT_MAX, "%s\n%s", x->title, x->prev);
    fig_textview_set(TV, t, n < FIG_TEXT_MAX ? n : FIG_TEXT_MAX);
    TV->editable = false;
    set_meta(x->at, x->ro);
    if (reachable()) ask_note(0);
    else toast("Your Mac isn't connected", 2, NULL);
    fig_nav_push(&NOTE, FIG_ENTER_PUSH);
}

static void note_raw(bool on, float x, float y, double t)
{
    if (!TV) return;
    if (on && toast_hit(x, y)) return;
    fig_textview_touch(TV, on, x, y, t);
}
static void note_step(float dt)
{
    if (!TV) return;
    fig_textview_step(TV, dt);
    NOTE.swipe = fig_textview_swipe(TV);
}
static void note_draw(const fig_xf_t *f, float a)
{
    if (!TV) return;
    fig_textview_draw(TV, f, a);
    draw_toast(f, a);
}
static void note_moving(const fig_xf_t *f, float a) { if (TV) fig_textview_draw_moving(TV, f, a); }
static bool note_box(int b[4]) { return TV && fig_textview_moving_box(TV, b); }
static fig_screen_t NOTE = { .name = "notes note", .app = &NOTES_APP, .step = note_step, .draw = note_draw, .raw = note_raw,
                             .draw_moving = note_moving, .moving_box = note_box };

static uint32_t text_sum(const char *t, int n)                   // FNV-1a: note/edit's "bsum" (the host's textSum)
{
    uint32_t h = 0x811c9dc5u;
    for (int i = 0; i < n; i++) h = (h ^ (uint8_t)t[i]) * 16777619u;
    return h;
}

/// A title cut to fit out (n bytes), never inside a character.
static void title_copy(char *out, size_t n, const char *s, int len)
{
    if (len < 0) len = (int)strlen(s);
    if ((size_t)len > n - 1) { len = (int)n - 1; while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) len--; }
    memcpy(out, s, (size_t)len);
    out[len] = 0;
}

/// The edits since the Mac's version as note/edit ops (one op: the changed span), durable, with the fingerprint of the
/// text they're against; in pieces when the words put in are long (a body is at most 4,000 bytes). The base follows what
/// was sent, piece by piece: a send that fails leaves the rest for the next try.
static void flush_edit(void)
{
    if (!TV || !N.o.dirty || !N.o.loaded || N.o.ro || !N.base) return;
    int n;
    const char *cur = fig_textview_text(TV, &n);
    int a, del, ins;
    fig_text_diff(N.base, N.baseLen, cur, n, &a, &del, &ins);
    N.o.dirty = false;
    if (!del && !ins) return;
    int done = 0, d = del;
    do {
        int k = ins - done;
        bool sent = false;
        for (;;) {
            if (k > 1200) k = 1200;
            while (k > 0 && !fig_utf8_boundary(cur, n, a + done + k)) k--;
            char *piece = heap_caps_malloc((size_t)k + 1, MALLOC_CAP_SPIRAM);
            if (!piece) break;
            memcpy(piece, cur + a + done, (size_t)k); piece[k] = 0;
            cJSON *o = cJSON_CreateObject(), *ops = cJSON_CreateArray(), *op = cJSON_CreateArray();
            char sum[12];
            snprintf(sum, sizeof sum, "%08x", (unsigned)text_sum(N.base, N.baseLen));
            cJSON_AddItemToArray(op, cJSON_CreateNumber(a + done)); cJSON_AddItemToArray(op, cJSON_CreateNumber(d));
            cJSON_AddItemToArray(op, cJSON_CreateString(piece));
            heap_caps_free(piece);
            cJSON_AddItemToArray(ops, op);
            cJSON_AddStringToObject(o, "id", N.o.id); cJSON_AddNumberToObject(o, "base", N.o.rev); cJSON_AddNumberToObject(o, "rev", N.o.rev + 1);
            cJSON_AddStringToObject(o, "bsum", sum);
            cJSON_AddItemToObject(o, "ops", ops);
            char *body = cJSON_PrintUnformatted(o);
            cJSON_Delete(o);
            int bl = body ? (int)strlen(body) : 0;
            if (bl > 3900 && k > 64) { cJSON_free(body); k /= 2; continue; }   // (escaped, it grew: a smaller piece)
            uint64_t mid;
            fig_err_t r = body ? fig_link_send(&NOTES_APP, "note/edit", body, bl, &(fig_link_send_t){ .host = host_id(), .flags = FIG_LINK_QUEUE, .ttl_s = FIG_LINK_NO_EXPIRY }, &mid) : FIG_ERR_FULL;
            cJSON_free(body);
            if (r != FIG_OK) { ESP_LOGW(TAG, "note/edit not queued: %d", r); toast("Edit not saved yet: storage full", 2.5, NULL); break; }
            ESP_LOGI(TAG, "note/edit %s rev %d: [%d,%d,+%d]", N.o.id, N.o.rev + 1, a + done, d, k);
            sent = true;
            break;
        }
        if (!sent) { N.o.dirty = true; N.o.editT = fig_now(); break; }      // (tried again after the next pause)
        // the base is now the text the Mac will have: this piece applied
        int at = a + done;
        memmove(N.base + at + k, N.base + at + d, (size_t)(N.baseLen - at - d));
        memcpy(N.base + at, cur + at, (size_t)k);
        N.baseLen += k - d;
        N.o.rev++;
        d = 0; done += k;
        if (k <= 0 && done < ins) break;
    } while (done < ins);
    note_t *x = note_by_id(N.o.id);
    if (x) {                                                          // the list shows the new title and start at once
        x->rev = N.o.rev; x->at = wall() ? wall() : x->at;
        const char *nl = memchr(cur, '\n', (size_t)n);
        title_copy(x->title, sizeof x->title, cur, nl ? (int)(nl - cur) : n);
        preview_of(cur, x->prev, sizeof x->prev);
        N.ver++;
    }
}

// ----- Settings (pushed from the list's last row) -----

enum { SR_HEAD, SR_WHERE, SR_MAC, SR_CLEAN, SR_MIC, SR_N };
static fig_button_t sb[SR_N];
static void s_item(fig_list_t *l, int i, const fig_xf_t *f, float a, float w, float h, float r, bool pressed)
{
    (void)l;
    if (i == SR_HEAD) { fig_list_header(f, a, "Settings", w / 2, 32); return; }
    fig_button_draw(f, a, &sb[i], 0, 0, w, h, r, 1, pressed);
}
static void s_build(void)
{
    if (!SL) SL = fig_list_alloc();
    if (!SL) return;
    snprintf(N.sWhere, sizeof N.sWhere, "%s", N.where[0] ? N.where : "Your Mac's Notes, when it answers");
    const char *cl = !strcmp(N.cleaner, "apple") ? "On your Mac (Apple Intelligence)"
                   : !strcmp(N.cleaner, "rules") ? "On your Mac (rules)" : "Your Mac's, when it answers";
    snprintf(N.sClean, sizeof N.sClean, "%s", N.cleanUp ? cl : "The words as heard");
    fig_perm_t m = fig_permission(&NOTES_APP, FIG_PERM_MIC);
    snprintf(N.sMic, sizeof N.sMic, "%s", m == FIG_PERM_ALLOWED ? "Allowed while you talk" : m == FIG_PERM_DENIED ? "Not allowed: Settings › Apps" : "Tap to allow");
    sb[SR_WHERE] = (fig_button_t){ .icon = -1, .label = "Where notes go", .sub = N.sWhere, .kind = FIG_BTN_PLAIN };
    sb[SR_MAC] = (fig_button_t){ .icon = -1, .label = "Show Mac notes", .sub = "Read only", .kind = FIG_BTN_CONTAINER,
                                 .trailing = N.showMac ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    sb[SR_CLEAN] = (fig_button_t){ .icon = -1, .label = "Clean up dictation", .sub = N.sClean, .kind = FIG_BTN_CONTAINER,
                                   .trailing = N.cleanUp ? FIG_TRAIL_SWITCH_ON : FIG_TRAIL_SWITCH_OFF };
    sb[SR_MIC] = (fig_button_t){ .icon = -1, .label = "Microphone", .sub = N.sMic, .kind = m == FIG_PERM_ASK ? FIG_BTN_CONTAINER : FIG_BTN_PLAIN };
    SL->n = SR_N; SL->draw = s_item;
    SL->h[0] = 92; SL->w[0] = 320; SL->r0[0] = 0;
    for (int i = 1; i < SR_N; i++) { SL->w[i] = 414; SL->r0[i] = 52; SL->h[i] = (int16_t)fig_button_height(&sb[i], 414); }
}
static void s_enter(void) { s_build(); if (SL) fig_list_reset(SL, FIG_LIST_PAD_TOP, FIG_LIST_PAD_BOTTOM, false); }
static void s_step(float dt) { if (SL) fig_list_step(SL, dt); }
static void s_draw(const fig_xf_t *f, float a) { if (SL) fig_list_draw(SL, f, a); }
static void s_press(float x, float y, bool d) { if (SL) fig_list_press(SL, x, y, d); }
static void s_tap(float x, float y)
{
    int i = SL ? fig_list_hit(SL, x, y) : -1;
    if (i == SR_MAC) { N.showMac = !N.showMac; fig_settings_set(&NOTES_APP, "nts.mac", N.showMac ? "1" : "0"); N.ver++; }
    else if (i == SR_CLEAN) { N.cleanUp = !N.cleanUp; fig_settings_set(&NOTES_APP, "nts.clean", N.cleanUp ? "1" : "0"); }
    else if (i == SR_MIC && fig_permission(&NOTES_APP, FIG_PERM_MIC) == FIG_PERM_ASK) fig_permission_request(&NOTES_APP, FIG_PERM_MIC, dict_allowed, NULL);
    else return;
    fig_sfx(FIG_SFX_CLICK);
    s_build();
}
static bool s_drag(int p, int axis, float dx, float dy, float v) { (void)dx; (void)v; return SL ? fig_list_drag(SL, p, axis, dy) : false; }
static const fig_screen_t SETTINGS = { .name = "notes settings", .app = &NOTES_APP, .enter = s_enter, .step = s_step, .draw = s_draw,
                                       .press = s_press, .tap = s_tap, .drag = s_drag };

// ----- the host's messages -----

static void on_link(const fig_link_event_t *e, void *ctx)
{
    (void)ctx;
    if (!Np) return;
    if (e->kind == FIG_LINK_EV_MESSAGE && !strcmp(e->msg->path, "status")) { take_status(e->msg->body, e->msg->len); return; }
    if (e->kind == FIG_LINK_EV_SAVED) {
        for (int i = 0; i < N.count; i++) if (N.n[i].pending && N.n[i].msg == e->msg->msg_id && N.n[i].st == ST_SAVING) { N.n[i].st = ST_QUEUED; save_list(); N.ver++; }
        return;
    }
    if (e->kind == FIG_LINK_EV_SENT || e->kind == FIG_LINK_EV_EXPIRED) {
        for (int i = 0; i < N.count; i++) {
            note_t *x = &N.n[i];
            if (!x->pending || x->msg != e->msg->msg_id) continue;
            if (e->status == FIG_OK) { if (x->st == ST_QUEUED || x->st == ST_SAVING) x->st = ST_DELIVERED; }
            else { ESP_LOGW(TAG, "voice note %s not delivered: %d", x->id, e->status); note_remove(x); }
            save_list(); N.ver++;
            break;
        }
        return;
    }
    if (e->kind == FIG_LINK_EV_REACH || e->kind == FIG_LINK_EV_GRANTS) { N.ver++; return; }
}

/// A durable message from the Mac: acknowledged when this returns FIG_OK, so the list must be on flash first.
static fig_err_t on_durable(const fig_link_msg_t *m, void *ctx)
{
    (void)ctx;
    if (!Np) return FIG_ERR_BUSY;
    const char *path = m->path;
    cJSON *j = cJSON_ParseWithLength(m->body, (size_t)m->len);
    if (!j) return FIG_ERR_ARG;
    bool saved = true;
    const char *id = jstr(j, "id");
    note_t *x = id ? note_by_id(id) : NULL;
    bool open = id && fig_nav_on_stack(&NOTE) && !strcmp(id, N.o.id);
    if (!strcmp(path, "note/saved") && id) {                          // the Mac wrote it up: cleaned, titled
        const char *t = jstr(j, "title"), *text = jstr(j, "text");
        if (!x && N.count < MAXN) { memmove(&N.n[1], &N.n[0], sizeof N.n[0] * (size_t)N.count); N.count++; x = &N.n[0]; memset(x, 0, sizeof *x); snprintf(x->id, sizeof x->id, "%s", id); x->at = wall(); }
        if (x) {
            x->pending = 0; x->st = ST_SAVED; x->later = cJSON_IsTrue(cJSON_GetObjectItem(j, "later"));
            x->rev = (int)jnum(j, "rev", 1);
            if (t) title_copy(x->title, sizeof x->title, t, -1);
            if (text) preview_of(text, x->prev, sizeof x->prev);
            saved = save_list() && saved; N.ver++;
            ESP_LOGI(TAG, "note/saved %s: \"%s\"", id, x->title);
        }
    } else if (!strcmp(path, "note/synced") && id) {
        if (x) { int rev = (int)jnum(j, "rev", 0); if (rev > x->rev) x->rev = rev; }
        ESP_LOGI(TAG, "note/synced %s rev %d: in Apple Notes", id, (int)jnum(j, "rev", 0));
    } else if (!strcmp(path, "note/changed") && id) {                 // the Mac's version (an edit there, or ours couldn't apply)
        const char *t = jstr(j, "title"), *text = jstr(j, "text");
        if (x) { if (t) title_copy(x->title, sizeof x->title, t, -1); if (text) preview_of(text, x->prev, sizeof x->prev); x->rev = (int)jnum(j, "rev", x->rev); }
        if (open) {
            flush_edit();
            if (text && !cJSON_IsTrue(cJSON_GetObjectItem(j, "more")) && jnum(j, "from", 0) == 0) note_loaded(text, (int)strlen(text), (int)jnum(j, "rev", 1));
            else { TV->editable = false; N.o.loaded = false; N.o.got = 0; N.o.retryAt = 0; if (reachable()) ask_note(0); }   // (read only until it's all here)
            toast("Changed on your Mac", 2, NULL);
        }
        ask_list(0);
        N.ver++;
    } else if (!strcmp(path, "note/gone") && id) {
        if (x) note_remove(x);
        saved = save_list() && saved; N.ver++;
        if (open) { toast("Deleted on your Mac", 2, NULL); N.o.dirty = false; fig_nav_back(); }
    } else if (!strcmp(path, "note/dictated") && id) apply_dictated(j, "file");
    cJSON_Delete(j);
    return saved ? FIG_OK : FIG_ERR_IO;                               // not on flash: it comes again
}

/// note/dictated (the durable message, or the live request's reply): the words said into the note, cleaned to fit.
static void apply_dictated(cJSON *j, const char *how)
{
    const char *id = jstr(j, "id"), *d = jstr(j, "d"), *text = jstr(j, "text"), *raw = jstr(j, "raw"), *err = jstr(j, "error");
    uint32_t dn = d && d[0] == 'd' ? (uint32_t)strtoul(d + 1, NULL, 10) : 0;
    bool open = id && fig_nav_on_stack(&NOTE) && !strcmp(id, N.o.id);
    if (open && TV && dn && dn == N.dict) {
        const char *words = !N.cleanUp && raw && raw[0] ? raw : text;
        if (err || !words || !words[0]) {
            fig_textview_unpend(TV, N.dict);
            toast(err && !strcmp(err, "no transcriber") ? "No transcriber on your Mac" : "No speech heard", 2.5, NULL);
        } else if (!fig_textview_resolve(TV, N.dict, words, (int)strlen(words))) toast("Not put in: the note changed", 2, NULL);
        N.dict = 0;
        ESP_LOGI(TAG, "note/dictated %s (%s): %.0f ms after release: \"%s\"", d, how, (fig_now() - N.dictT0) * 1000, words ? words : (err ? err : ""));
    } else ESP_LOGI(TAG, "note/dictated %s for %s (%s): not open now, or answered already (dropped)", d ? d : "?", id ? id : "?", how);
}

// ----- the app -----

static void on_open(void)
{
    if (fig_nav_has(&MAIN)) fig_nav_jump(NULL);
    fig_nav_push(&MAIN, FIG_ENTER_PUSH);
}

/// The top button on the list: a Quick note (pressed again, the blind closes and saves: the OS's); in a note being edited:
/// the editing ends (then, as on any screen, the face).
static bool on_top_press(void)
{
    if (Np && TV && fig_nav_top() == &NOTE && fig_textview_end_editing(TV)) { fig_sfx(FIG_SFX_CLICK); return true; }   // editing ends first
    if (!Np || fig_nav_top() != &MAIN || state() != S_READY || fig_menu_up()) return false;
    fig_top_bar_open(bar_now(), 0);
    return true;
}

static void on_lock(void)
{
    if (!Np) return;
    if (N.recording) fig_menu_close();                               // the recording is saved before the mic stops
    if (N.dict && TV) { bool l; if (fig_textview_pending_id(TV, &l) == N.dict && l) tv_mic(TV, FIG_TV_MIC_STOP); }
}

// the console: `notes add TEXT` (a text note, for a board on a desk), `notes` (the list)
static char consoleText[121];
static volatile bool consoleAdd;
static void cmd(const char *a, const char *rest)
{
    if (!Np) return;
    char buf[160];
    snprintf(buf, sizeof buf, "%s%s%s", a ? a : "", rest && *rest ? " " : "", rest ? rest : "");
    if (!strncmp(buf, "add ", 4)) {
        size_t n = strnlen(buf + 4, sizeof consoleText - 1);
        memcpy(consoleText, buf + 4, n); consoleText[n] = 0;
        for (char *c = consoleText; *c; c++) if (*c == '_') *c = ' ';
        consoleAdd = true;
        printf("@OK notes add\n");
        return;
    }
    int ra = -1, rb = -1;
    if (TV && N.o.id[0]) fig_textview_range(TV, &ra, &rb);
    printf("@OK notes: %d in the list, %d waiting; open %s rev %d, cursor %d…%d%s\n", N.count, fig_link_outbox(&NOTES_APP, NULL, 0), N.o.id[0] ? N.o.id : "-",
           N.o.rev, ra, rb, N.dict ? " (dictating)" : "");
    for (int i = 0; i < N.count; i++) printf("  %s%s rev %d: %s | %s\n", N.n[i].id, N.n[i].pending ? " (pending)" : N.n[i].ro ? " (ro)" : "", N.n[i].rev, N.n[i].title, N.n[i].prev);
}
static void add_text(const char *text)
{
    char id[16];
    snprintf(id, sizeof id, "n%08x", (unsigned)esp_random());
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id); cJSON_AddStringToObject(o, "text", text);
    cJSON_AddNumberToObject(o, "at", wall()); cJSON_AddStringToObject(o, "src", "text");
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (s) fig_link_send(&NOTES_APP, "note/add", s, (int)strlen(s), &(fig_link_send_t){ .host = host_id(),
                                                                                        .flags = FIG_LINK_QUEUE, .ttl_s = FIG_LINK_NO_EXPIRY }, NULL);
    cJSON_free(s);
}

static void on_frame(float dt)
{
    (void)dt;
    if (!Np) return;
    if (consoleAdd) { consoleAdd = false; add_text(consoleText); }
    if (N.recording) {
        float lv = fig_mic_level();
        N.level[N.li] = lv < 0 ? 0 : lv; N.li = (N.li + 1) % LEVELS;
        if (!fig_mic_live()) { N.recording = false; fig_menu_close(); toast("Recording stopped", 2, NULL); }   // the system stopped it
        else if (fig_mic_seconds() >= MAX_S - 0.5f) fig_menu_close();                                          // the most a note holds: saved
    }
    if (N.undoWav && fig_now() > N.undoUntil) { heap_caps_free(N.undoWav); N.undoWav = NULL; }
    bool onStack = fig_nav_on_stack(&NOTE);
    if (onStack && N.o.dirty && fig_now() - N.o.editT >= EDIT_PAUSE) flush_edit();
    if (!onStack && N.o.id[0]) {                                     // the note was left: its edits go now
        flush_edit();
        dict_drop();
        if (TV) fig_textview_put_away(TV);
        if (N.o.getReq) { fig_link_cancel(N.o.getReq); N.o.getReq = 0; }
        N.o.id[0] = 0;
    }
    if (N.lv.on) live_pump();                                        // the live clip's rest, then its request
    if (onStack && N.dict && N.dictWaitingMac && reachable() && TV) {  // the Mac is back: the dots
        bool l;
        if (fig_textview_pending_id(TV, &l) == N.dict && !l) fig_textview_pending_wait(TV, N.dict, NULL);
        N.dictWaitingMac = false;
    }
    if (onStack && !N.o.loaded && !N.o.getReq && !N.o.gone && reachable() && N.o.id[0] && fig_now() >= N.o.retryAt) ask_note(0);
    // a note open, a recording or a dictation on its way: the screen stays on (API 1.18; 10 min after the last touch at most)
    fig_screen_keep_on(&NOTES_APP, N.recording || N.dict || fig_nav_top() == &NOTE);
}

static void on_start(void)
{
    Np = heap_caps_calloc(1, sizeof *Np, MALLOC_CAP_SPIRAM);
    if (!Np) return;
    N.tmp = heap_caps_calloc(MAXN, sizeof(note_t), MALLOC_CAP_SPIRAM);
    char v[4] = "";
    N.showMac = !(fig_settings_get(&NOTES_APP, "nts.mac", v, sizeof v) && v[0] == '0');
    N.cleanUp = !(fig_settings_get(&NOTES_APP, "nts.clean", v, sizeof v) && v[0] == '0');
    fig_settings_get(&NOTES_APP, "nts.where", N.where, sizeof N.where);
    fig_settings_get(&NOTES_APP, "nts.folder", N.folder, sizeof N.folder);
    fig_link_register(&NOTES_APP, &(fig_link_app_t){ .on_event = on_link, .on_durable = on_durable, .version = 2,
                                                    .outbox_bytes = 1024 * 1024 });
    load_list();
    fig_console_add("notes", cmd);
}

static int badge(void) { return Np ? fig_link_outbox(&NOTES_APP, NULL, 0) : 0; }

extern const fig_app_icon_t NOTES_ICON;   // notes_icon.c (tools/gen-app-icons.py, design/round-shell/icons/notes.svg)
const fig_app_t NOTES_APP = { .icon_image = &NOTES_ICON,
    .needs = FIG_HW_MIC, /* left out on a board without a microphone: a quick note by voice is what it is for */
    .id = "notes", .name = "Notes", .icon = FIG_ICON_EDIT, .seed = 0xFACD35,
    .on_start = on_start, .on_frame = on_frame, .on_open = on_open, .on_lock = on_lock, .on_top_press = on_top_press, .badge = badge,
};
