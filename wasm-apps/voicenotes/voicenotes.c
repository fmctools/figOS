// Notes as an installable app (id "voicenotes": the store has a "notes" for the stock firmware): notes said to the watch.
// The microphone's samples become 8 kHz ADPCM in the app's own memory as they come and go to the phone as they can; FMC
// Companion's audio.transcribe (its docs/miniapp-rpc.md) gives the words, which are kept in the app's store, a key a note.
// The recording stays in memory until its words are kept, so a phone that isn't there costs a tap on Try again.
// With "Copy to phone" on, each note is a file in the folder the user chose for the app there (documents.*), one way: the
// watch's text goes out, a file changed on the phone is left alone.
// ponytail: a recording that isn't words yet is lost when the OS unloads the app (30 s after it's left); 120 KB in the
// store a time would keep it.
#include "../util.h"

FIG_APP("voicenotes", "Notes", "FACD35", "edit");
FIG_ICON("voicenotes.icon");

// ----- the notes: one store key a note ("n00" …), its head and then its text, so each change is one write -----
#define NOTES_MAX 50
#define SLOTS 60                                                // the rest: deleted ones whose file on the phone has to go
#define TEXT_MAX 3600                                           // a note's; a value's most is 3,968, a file's in one go 3,836
#define PRE 96
#define MAGIC 0x314E                                            // "N1"
enum { DELETED = 1, FILED = 2 };                                // FILED: it has a file on the phone (doc, rev)
typedef struct { uint16_t magic, len; uint32_t flags, uid, changed, ver, synced, rev; uint8_t doc[16]; } head_t;   // changed: local seconds since 1970; synced: the ver in the file
typedef struct { head_t h; char text[TEXT_MAX]; } note_t;
#define HEAD ((int)sizeof(head_t))
static struct { head_t h; uint8_t used, n, cut; char pre[PRE]; } N[SLOTS];   // the heads and first words of all; cut: the title's length
static note_t O;                                                // the open note
static int cur = -1;                                            // its slot
static int loaded, wiping, live;                                // wiping: "delete all" goes on, a few a frame

enum { LIST, NOTE, REC, BUSY, FAILED, MIC };                    // what shows
static int view, back;                                          // back: LIST or NOTE, where the recording began
static int appendTo = -1;                                       // the note the words go to (its slot), -1: a new one

// what went wrong, with the speech (trouble) or the files (docTrouble)
enum { T_NONE, T_ASK, T_DENIED, T_UNAVAILABLE, T_SILENT, T_OLD, T_LOST, T_STORE, T_FULL };
static int trouble, docTrouble;

// ----- the recording -----
#define BLOCK 120                                               // 3 bytes of state, then 234 samples at 4 bits
#define SAMPLES 234
#define BLOCKS_MAX 1025                                         // 30 s
#define BLOCKS_MIN 40                                           // the phone takes no less than a second
static uint8_t *aud;                                            // the blocks (memory grown for them at the first recording)
static int room, blocks, ended;                                 // room: blocks that fit; ended: all samples are in
static int recording;                                           // the microphone is on
static double recAt, grewAt;                                    // grewAt: when the last samples came
static int adPred, adIdx;

// ----- the phone: one request at a time -----
enum { J_NONE, J_GET, J_PUT, J_SPEECH, J_CREATE, J_WRITE, J_REMOVE };
static int job;
static uint8_t id;
static double due;                                              // the answer's deadline
enum { U_IDLE, U_START, U_SEND, U_FINISH, U_RESULT };
static int up, sent, tries;                                     // the upload
static uint8_t sid, op[16];
static double upAt, upBy;                                       // its next step, and when it's given up
#define RECORD 121
#define WORDS 24                                                // records of a transcript, at most
static char words[WORDS * RECORD + 1];
static uint8_t wlen[WORDS];
static uint32_t whave;
static int wordsN;                                              // the words to keep (0: none yet)

static int copyOn, setTodo;                                     // the switch; setTodo: J_GET or J_PUT to do
static double setAt, setWait, docAt, docWait;
static uint8_t out[36 + TEXT_MAX];                              // a file's new text on its way
static int outN, part, parts, jslot;
static uint32_t jver, juid;                                     // the note it's for

static float shown[9];                                          // the level's bars, newest first
static double barAt;
static int held;                                                // the pressed circle: 1 ×, 2 ✓

static void show(int v);
static void rows_build(int top);

// ----- dates and texts -----
static int days_of(int y, int m, int d)                         // (H. Hinnant's days_from_civil)
{
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400, doy = (153 * ((m + 9) % 12) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static uint32_t stamp(void)                                     // now; without a clock: after the newest note
{
    int t = fig_date(), s = fig_clock();
    uint32_t last = 0;
    if (t && s >= 0) return (uint32_t)days_of(t / 10000, t / 100 % 100, t % 100) * 86400u + (uint32_t)s;
    for (int i = 0; i < SLOTS; i++) if (N[i].used && N[i].h.changed > last) last = N[i].h.changed;
    return last + 1;
}
static int put_day(char *b, int n, int day)                     // "24 Dec"
{
    static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    int z = day + 719468, era = z / 146097, doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    n = put(b, putn(b, n, doy - (153 * mp + 2) / 5 + 1), " ");
    memcpy(b + n, MON + 3 * ((mp + 2) % 12), 3);
    return n + 3;
}
static int put_when(char *b, uint32_t t, int whole)             // "10:02", "Yesterday", "24 Dec"; whole: with the time
{
    int day = (int)(t / 86400), m = (int)(t % 86400 / 60), h = m / 60, n = 0, now = fig_date();
    int ago = now ? days_of(now / 10000, now / 100 % 100, now % 100) - day : 0;
    if (day < 365) return put(b, 0, "Note");                    // (made with no clock)
    if (ago) {
        n = ago == 1 ? put(b, 0, "Yesterday") : put_day(b, 0, day);
        if (!whole) return n;
        n = put(b, n, " ");
    }
    if (fig_clock_24h()) return put2(b, put(b, put2(b, n, h), ":"), m % 60);
    n = put2(b, put(b, putn(b, n, h % 12 ? h % 12 : 12), ":"), m % 60);
    return put(b, n, h < 12 ? " AM" : " PM");
}
static int utf8_cut(const char *s, int n, int max)              // at most max of n bytes, whole characters
{
    if (n <= max) return n;
    while (max > 0 && ((uint8_t)s[max] & 0xC0) == 0x80) max--;
    return max;
}
/// Control characters and doubled blanks out, in place; the new length.
static int tidy(char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i] == '\n' || s[i] == '\r' ? '\n' : (uint8_t)s[i] < ' ' || s[i] == 0x7F ? ' ' : s[i];
        if ((c == ' ' || c == '\n') && (!k || s[k - 1] == ' ' || s[k - 1] == '\n')) { if (k && c == '\n') s[k - 1] = c; continue; }
        s[k++] = c;
    }
    while (k && (s[k - 1] == ' ' || s[k - 1] == '\n')) k--;
    return k;
}
/// The words of s from `at` that fit in w (a line); the bytes, without the blank after it. A word wider than w is cut.
static int fit(int type, const char *s, int n, int at, float w)
{
    int end = at, i = at;
    while (i < n && s[i] != '\n') {
        int j = i;
        while (j < n && s[j] == ' ') j++;
        while (j < n && s[j] != ' ' && s[j] != '\n') j++;
        if (j - at > 120 || fig_text_width(type, s + at, j - at) > w) break;
        end = i = j;
    }
    if (end > at || at >= n || s[at] == '\n') return end - at;
    int l, k = 0;                                               // one long word: by characters
    do {
        l = k++;
        while (at + k < n && ((uint8_t)s[at + k] & 0xC0) == 0x80) k++;
    } while (at + k <= n && k <= 120 && (!l || fig_text_width(type, s + at, k) <= w));
    return l;
}

#define PAD 24.0f
#define ROW_W 414.0f
#define TEXT_W (ROW_W - 2 * PAD)
/// The title: the first sentence or line when it's short, else the words that fit.
static int title_of(const char *s, int n)
{
    int f = fit(FIG_T_TITLE_MEDIUM, s, n, 0, TEXT_W);
    for (int i = 1; i < f; i++) if ((s[i - 1] == '.' || s[i - 1] == '!' || s[i - 1] == '?') && s[i] == ' ') return i;
    return f;
}

// ----- the store -----
static int key(char *k, int i) { k[0] = 'n'; return put2(k, 1, i); }
static void peek(int i, const char *text)                       // the row's words from the text
{
    N[i].n = (uint8_t)utf8_cut(text, N[i].h.len, PRE);
    memcpy(N[i].pre, text, N[i].n);
    N[i].cut = (uint8_t)title_of(N[i].pre, N[i].n);
}
static void count(void) { live = 0; for (int i = 0; i < SLOTS; i++) live += N[i].used && !(N[i].h.flags & DELETED); }
static int keep(int i, const note_t *o)                         // writes slot i; FIG_OK or an error, and then nothing changed
{
    char k[4];
    int r = fig_store_put(k, key(k, i), o, HEAD + o->h.len);
    if (r != FIG_OK) return r;
    N[i].h = o->h; N[i].used = 1;
    peek(i, o->text);
    count();
    return FIG_OK;
}
static int keep_head(int i, const head_t *h)                    // the same text under a new head
{
    static note_t t;
    char k[4];
    if (h->len && fig_store_get(k, key(k, i), &t, sizeof t) != HEAD + h->len) return FIG_ERR_IO;
    t.h = *h;
    int r = keep(i, &t);
    if (r == FIG_OK && i == cur) O.h = *h;
    return r;
}
static int drop(int i)
{
    char k[4];
    int r = fig_store_delete(k, key(k, i));
    if (r != FIG_OK && r != FIG_ERR_NOT_FOUND) return 0;
    N[i].used = 0;
    count();
    return 1;
}
/// Deletes a note; while its file on the phone has to go too (one may be made just now), its head stays, marked.
static int erase(int i)
{
    if (!copyOn || !(N[i].h.flags & FILED || (job >= J_CREATE && jslot == i))) return drop(i);
    head_t h = N[i].h;
    h.flags |= DELETED; h.len = 0; h.ver++;
    return keep_head(i, &h) == FIG_OK;
}
static int free_slot(void)
{
    if (live >= NOTES_MAX) return -1;
    for (int i = 0; i < SLOTS; i++) if (!N[i].used) return i;
    for (int i = 0; i < SLOTS; i++) if (N[i].h.flags & DELETED) return i;   // ponytail: its file stays on the phone
    return -1;
}
static void load(void)
{
    static struct { head_t h; char pre[PRE + 1]; } t;           // (a longer value: as much as fits is copied)
    char k[4];
    for (int i = 0; i < SLOTS; i++) {
        memset(&t, 0, sizeof t);
        int r = fig_store_get(k, key(k, i), &t, sizeof t);
        N[i].used = (r > 0 || r == FIG_ERR_TOO_BIG) && t.h.magic == MAGIC && t.h.len <= TEXT_MAX;
        if (N[i].used) { N[i].h = t.h; peek(i, t.pre); }
    }
    copyOn = load_int("copy", 0, 0, 1);
    loaded = 1;
    count();
}
static int open_note(int i)
{
    char k[4];
    if (fig_store_get(k, key(k, i), &O, sizeof O) != HEAD + N[i].h.len) return 0;
    cur = i;
    return 1;
}

/// The words into their note. T_NONE, or why they aren't kept (they stay in `words`).
static int keep_words(void)
{
    int n = tidy(words, wordsN), i = appendTo;
    if (i >= 0 && (!N[i].used || (N[i].h.flags & DELETED) || N[i].h.len + 1 + n > TEXT_MAX || !open_note(i))) i = -1;   // full: a note of its own
    if (i < 0) {
        if ((i = free_slot()) < 0) return T_FULL;
        uint32_t uid = stamp();                                 // its id for the phone's files: never used twice
        for (int k = 0; k < SLOTS; k++) if (N[k].used && N[k].h.uid >= uid) uid = N[k].h.uid + 1;
        memset(&O.h, 0, sizeof O.h);
        O.h.magic = MAGIC; O.h.uid = uid;
    } else O.text[O.h.len++] = '\n';
    memcpy(O.text + O.h.len, words, (size_t)n);
    O.h.len = (uint16_t)(O.h.len + n);
    O.h.ver++;
    O.h.changed = stamp();
    int r = keep(i, &O);
    if (r != FIG_OK) { cur = -1; return r == FIG_ERR_FULL || r == FIG_ERR_QUOTA ? T_FULL : T_STORE; }
    cur = i;
    wordsN = 0;
    docAt = 0;
    return T_NONE;
}

// ----- the sound: 16 kHz to 8 kHz, then IMA ADPCM -----
static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166,
    1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845,
    8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767 };
static int adpcm(int s)
{
    static const int8_t TURN[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
    int step = STEP[adIdx], diff = s - adPred, code = 0, delta = step >> 3;
    if (diff < 0) { code = 8; diff = -diff; }
    if (diff >= step) { code |= 4; diff -= step; delta += step; }
    step >>= 1;
    if (diff >= step) { code |= 2; diff -= step; delta += step; }
    step >>= 1;
    if (diff >= step) { code |= 1; delta += step; }
    adPred += code & 8 ? -delta : delta;
    adPred = adPred > 32767 ? 32767 : adPred < -32768 ? -32768 : adPred;
    adIdx += TURN[code & 7];
    adIdx = adIdx < 0 ? 0 : adIdx > 88 ? 88 : adIdx;
    return code;
}
/// A block of 2 × SAMPLES samples at 16 kHz (and the two after them, for the low-pass).
static void encode(const int16_t *x, uint8_t *b)
{
    b[0] = (uint8_t)adPred; b[1] = (uint8_t)(adPred >> 8); b[2] = (uint8_t)adIdx;
    for (int i = 0; i < SAMPLES; i++, x += 2) {
        int c = adpcm((x[0] + 3 * x[1] + 3 * x[2] + x[3] + 4) >> 3);
        if (i & 1) b[3 + i / 2] |= (uint8_t)(c << 4); else b[3 + i / 2] = (uint8_t)c;
    }
}
static int grow(void)                                           // memory for the longest recording, or for half of it
{
    if (aud) return 1;
#ifdef __wasm__
    for (int pages = 2; pages; pages--) {
        size_t was = __builtin_wasm_memory_grow(0, (size_t)pages);
        if (was == (size_t)-1) continue;
        aud = (uint8_t *)(was * 65536);
        room = pages * 65536 / BLOCK;
        if (room > BLOCKS_MAX) room = BLOCKS_MAX;
        return 1;
    }
    return 0;
#else
    static uint8_t all[BLOCKS_MAX * BLOCK];
    aud = all; room = BLOCKS_MAX;
    return 1;
#endif
}
/// What the microphone has so far into blocks, a few a frame.
static void take_sound(void)
{
    static int16_t pcm[2 * SAMPLES + 2];
    for (int k = 0; k < 6 && blocks < room && !ended; k++) {
        int n = fig_mic_read(blocks * 2 * SAMPLES, pcm, sizeof pcm);
        if (n < 2 * SAMPLES + 2) {
            if (recording) return;                              // (the rest of the block comes)
            ended = n < 2;
            if (n < 0) n = 0;
            memset(pcm + n, 0, (size_t)(2 * SAMPLES + 2 - n) * 2);
            if (ended) break;
        }
        grewAt = fig_now();
        encode(pcm, aud + blocks++ * BLOCK);
        if (n < 2 * SAMPLES + 2) ended = 1;
    }
    if (!recording && blocks >= room) ended = 1;
    if (!ended) return;
    memset(pcm, 0, sizeof pcm);
    while (blocks && blocks < BLOCKS_MIN) encode(pcm, aud + blocks++ * BLOCK);
}

// ----- the phone -----
static int rpc(int method, const void *a, int n)                // a request under `id`
{
    uint8_t m[FIG_PHONE_MSG] = { 'R', '1', 'Q', id, (uint8_t)method };
    memcpy(m + 5, a, (size_t)n);
    return fig_phone_send(m, 5 + n);
}
static void new_id(void) { if (!++id) id = 1; }
static int t_of(int status) { return status == 4 ? T_ASK : status == 2 ? T_DENIED : status == 3 ? T_UNAVAILABLE : T_LOST; }

static void speech_begin(void)
{
    up = blocks ? U_START : U_IDLE;
    sent = tries = 0; upAt = 0;
}
static void speech_cancel(void)                                 // the phone may forget it (no answer is waited for)
{
    uint8_t a[17] = { 3 };
    memcpy(a + 1, op, 16);
    if (up >= U_SEND) { new_id(); rpc(0x42, a, 17); }
    if (job == J_SPEECH) job = J_NONE;
    up = U_IDLE;
}
static void forget(void) { speech_cancel(); blocks = wordsN = 0; ended = 0; trouble = T_NONE; }
static void fail(int t)
{
    if (job == J_SPEECH) job = J_NONE;
    up = U_IDLE;
    trouble = t;
    upAt = fig_now() + 10;                                      // (T_ASK, T_SILENT: tried again by itself)
    if (view == BUSY || view == FAILED) {
        if (view == BUSY) fig_sfx(FIG_SFX_FAILURE);
        show(FAILED);
    }
}
static void done(void)                                          // the words are here
{
    int full = appendTo >= 0 && N[appendTo].h.len + 1 + wordsN > TEXT_MAX, t = keep_words();
    up = U_IDLE;
    blocks = 0;
    if (t) { fail(t); return; }
    trouble = T_NONE;
    fig_sfx(FIG_SFX_SUCCESS);
    show(NOTE);
    if (full) fig_confirm(1, FIG_S("Full: a new note"));
}
static void nothing(void) { forget(); show(back); fig_confirm(0, FIG_S("Didn\u2019t hear any words")); }

static void speech_step(double t)
{
    uint8_t a[3 + BLOCK];
    if (job == J_SPEECH && t >= due) {                          // no answer: again, or enough
        job = J_NONE;
        if (++tries >= 4 || (up >= U_FINISH && t > upBy)) { fail(T_SILENT); return; }
    }
    if (up == U_IDLE || job != J_NONE || t < upAt) return;
    if (up == U_START) {
        new_id();
        a[0] = 0; a[1] = 1;                                     // start, IMA ADPCM at 8 kHz
        int r = rpc(0x42, a, 2);
        if (r == FIG_ERR_BUSY) { upAt = t + 0.2; return; }
        if (r != FIG_OK) { fail(T_SILENT); return; }
        sid = id; job = J_SPEECH; due = t + 3;
    } else if (up == U_SEND) {
        id = sid;                                               // (the stream's own)
        for (int k = 0; k < 6 && sent < blocks; k++) {
            a[0] = 1; a[1] = (uint8_t)sent; a[2] = (uint8_t)(sent >> 8);
            memcpy(a + 3, aud + sent * BLOCK, BLOCK);
            int r = rpc(0x42, a, 3 + BLOCK);
            if (r == FIG_ERR_BUSY) return;
            if (r != FIG_OK) { fail(T_SILENT); return; }
            sent++;
        }
        if (sent == blocks && ended) { up = U_FINISH; tries = 0; upBy = t + 45; }
    } else {
        uint8_t f[17] = { up == U_FINISH ? 2 : 4 };
        memcpy(f + 1, op, 16);
        if (t > upBy) { fail(T_UNAVAILABLE); return; }
        new_id();
        int r = rpc(0x42, f, 17);
        if (r == FIG_ERR_BUSY) { upAt = t + 0.2; return; }
        if (r != FIG_OK) { fail(T_SILENT); return; }
        whave = 0;
        job = J_SPEECH; due = t + 5;
    }
}
static void speech_answer(int st, int i, int total, const uint8_t *r, int n)
{
    if (st) { fail(up == U_START && st == 1 ? T_OLD : t_of(st)); return; }
    if (up == U_START) {
        if (n != 16) { fail(T_OLD); return; }
        memcpy(op, r, 16);
        job = J_NONE; up = U_SEND; tries = 0;
        if (view == FAILED) show(BUSY);
        return;
    }
    if (up < U_FINISH || total < 1 || total > WORDS + 1 || i >= total) return;
    if (!i) {
        tries = 0;
        if (n == 1 && r[0] == 2) { nothing(); return; }
        if (n != 1 || r[0] != 1) { job = J_NONE; up = U_RESULT; upAt = fig_now() + 0.7; return; }   // not yet
    } else {
        memcpy(words + (i - 1) * RECORD, r, (size_t)n);
        wlen[i - 1] = (uint8_t)n;
    }
    whave |= 1u << i;
    if (whave != (1u << total) - 1) return;
    job = J_NONE;
    wordsN = 0;
    for (int k = 0; k < total - 1; k++) { memmove(words + wordsN, words + k * RECORD, wlen[k]); wordsN += wlen[k]; }
    if (!(wordsN = tidy(words, wordsN))) { nothing(); return; }
    done();
}

// the switch, kept on the phone (its settings page has it too) and here: a change here goes out before it's read again
static void set_copy(int on)
{
    if (on == copyOn) return;
    copyOn = on;
    save_int("copy", on);
    docTrouble = T_NONE; docAt = 0; docWait = 2;
    if (!on) for (int i = 0; i < SLOTS; i++) if (N[i].used && (N[i].h.flags & DELETED)) drop(i);   // (their files stay)
    rows_build(-1);
}
static void settings_begin(void) { setTodo = load_int("copyNew", 0, 0, 1) ? J_PUT : J_GET; setAt = 0; setWait = 3; }
static void settings_step(double t)
{
    if (!setTodo || job != J_NONE || t < setAt) return;
    const uint8_t putIt[] = { 0, 1, 4, 'c', 'o', 'p', 'y', (uint8_t)('0' + copyOn) };
    new_id();
    int r = setTodo == J_PUT ? rpc(0x61, putIt, sizeof putIt) : rpc(0x60, "copy", 4);
    setAt = t + (r == FIG_ERR_BUSY ? 0.3 : setWait);
    if (r == FIG_ERR_BUSY) return;
    setWait = fmin(setWait * 2, 60);
    if (r == FIG_OK) { job = setTodo; due = t + 3; }
}
static void settings_answer(int st, int i, int total, const uint8_t *r, int n)
{
    if (job == J_PUT) save_int("copyNew", 0);
    else if (!st && total > 1 && !i) return;                    // the length: the value comes too
    else if (!st) set_copy(total > 1 && n == 1 && r[0] == '1');
    job = J_NONE; setTodo = 0;
}

// the files: an operation has the note's id, its version and what it does as its id, so a repeated one counts once
static int waiting(void)                                        // notes with something to say to the phone
{
    int n = 0;
    for (int i = 0; copyOn && i < SLOTS; i++) n += N[i].used && N[i].h.synced != N[i].h.ver;
    return n;
}
static void op_id(uint8_t *b, int kind)
{
    const head_t *h = &N[jslot].h;
    memset(b, 0, 16);
    memcpy(b, "FNOT", 4); memcpy(b + 4, &h->uid, 4); memcpy(b + 8, &h->ver, 4); b[12] = (uint8_t)kind;
}
static void doc_later(int t)
{
    job = J_NONE;
    int was = docTrouble;
    docTrouble = t;
    docWait = fmin(docWait * 2, 60);
    docAt = fig_now() + docWait;
    if (was != t && view == LIST) rows_build(-1);
}
static void doc_step(double t)
{
    if (job != J_NONE ? job != J_WRITE || part >= parts : !copyOn || setTodo || t < docAt || (view != LIST && view != NOTE)) return;
    if (job == J_NONE) {
        for (jslot = 0; jslot < SLOTS && !(N[jslot].used && N[jslot].h.synced != N[jslot].h.ver); ) jslot++;
        if (jslot == SLOTS) return;
        const head_t *h = &N[jslot].h;
        if ((h->flags & (DELETED | FILED)) == DELETED) { drop(jslot); return; }
        int what = h->flags & DELETED ? J_REMOVE : h->flags & FILED ? J_WRITE : J_CREATE;
        jver = h->ver; juid = h->uid;
        op_id(out, what);
        memcpy(out + 16, h->doc, 16); memcpy(out + 32, &h->rev, 4);
        outN = 36; part = parts = 1;
        if (what == J_CREATE) {
            int n = utf8_cut(N[jslot].pre, N[jslot].cut, 45);
            memcpy(out + 17, N[jslot].pre, (size_t)n);
            n = put((char *)out + 17, n, ".md");
            out[16] = (uint8_t)n; outN = 17 + n;
        } else if (what == J_WRITE) {
            static note_t o;
            char k[4];
            if (fig_store_get(k, key(k, jslot), &o, sizeof o) != HEAD + h->len) { docAt = t + 60; return; }
            memcpy(out + 36, o.text, h->len);
            outN = 36 + h->len;
            parts = (outN + RECORD - 1) / RECORD; part = 0;
        }
        new_id();
        if (what != J_WRITE) {
            int r = rpc(what == J_CREATE ? 0xA2 : 0xA5, out, outN);
            if (r != FIG_OK) { if (r == FIG_ERR_BUSY) docAt = t + 0.2; else doc_later(T_SILENT); return; }
        }
        job = what;
        due = t + 8;
        if (what != J_WRITE) return;
    }
    for (int k = 0; k < 6 && part < parts; k++, part++) {
        uint8_t a[2 + RECORD] = { (uint8_t)part, (uint8_t)parts };
        int n = part < parts - 1 ? RECORD : outN - part * RECORD;
        memcpy(a + 2, out + part * RECORD, (size_t)n);
        int r = rpc(0xA3, a, 2 + n);
        if (r == FIG_ERR_BUSY) return;
        if (r != FIG_OK) { doc_later(T_SILENT); return; }
        due = t + 8;
    }
}
static void doc_answer(int st, const uint8_t *r, int n)
{
    int what = job;
    head_t h = N[jslot].h;
    if (!N[jslot].used || h.uid != juid) { job = J_NONE; return; }   // (deleted meanwhile)
    if (st == 6 || st == 7 || (st == 1 && what == J_WRITE && docTrouble == T_LOST)) {   // changed or gone on the phone: that file is left alone
        job = J_NONE;
        if (what == J_REMOVE) drop(jslot);
        else { h.flags &= ~(uint32_t)FILED; h.ver++; keep_head(jslot, &h); }            // and the note gets a new one
        docAt = fig_now() + 1;
        return;
    }
    if (st) { doc_later(st == 1 ? what == J_CREATE ? T_OLD : T_LOST : t_of(st)); return; }
    if (n < 21 || r[0]) { doc_later(docTrouble); return; }      // (queued there: asked again)
    job = J_NONE;
    docTrouble = T_NONE; docWait = 2; docAt = 0;
    if (what == J_REMOVE) drop(jslot);
    else {
        memcpy(h.doc, r + 1, 16); memcpy(&h.rev, r + 17, 4);
        h.flags |= FILED;
        if (what == J_WRITE) h.synced = jver;
        if (keep_head(jslot, &h) != FIG_OK) docAt = fig_now() + 60;
    }
    if (view == LIST) rows_build(-1);
}

static void take(const uint8_t *m, int n)                       // "R1A" id status index total record, or "R1C"
{
    if (n == 3 && m[2] == 'C') { if (setTodo != J_PUT) settings_begin(); return; }
    if (n < 7 || m[3] != id) return;
    if (job == J_SPEECH) speech_answer(m[4], m[5], m[6], m + 7, n - 7);
    else if (up == U_SEND && m[3] == sid && m[4]) fail(t_of(m[4]));   // (a chunk it didn't take)
    else if (job == J_GET || job == J_PUT) settings_answer(m[4], m[5], m[6], m + 7, n - 7);
    else if (job >= J_CREATE) doc_answer(m[4], m + 7, n - 7);
}

// ----- what's asked of it -----
static void rec_start(int to)
{
    static const char FULL[] = "Full: delete a note";
    if (blocks || wordsN) { show(FAILED); return; }             // one is still held: that first
    if (to < 0 && live >= NOTES_MAX) { fig_sfx(FIG_SFX_FAILURE); fig_confirm(0, FIG_S(FULL)); return; }
    appendTo = to; back = to < 0 ? LIST : NOTE;
    if (!grow()) { fig_confirm(0, FIG_S("Not enough memory")); return; }
    fig_sfx(FIG_SFX_START);                                     // (before the microphone: it would hear it)
    int r = fig_mic_start();
    if (r == FIG_ERR_BUSY) { fig_confirm(0, FIG_S("Microphone is busy")); return; }
    if (r != FIG_OK) { show(MIC); return; }                     // the system asks, or was told no
    fig_vibrate(30, 0.4f);
    recording = 1; ended = 0; trouble = T_NONE; adPred = adIdx = 0;
    recAt = grewAt = fig_now();
    memset(shown, 0, sizeof shown);
    held = 0;
    speech_begin();
    up = U_START;                                               // it goes out while it's said
    show(REC);
}
/// The microphone off. ok: to words (unless nobody spoke); else dropped.
static void rec_stop(int ok)
{
    int r = fig_mic_stop();
    recording = 0;
    if (!ok) { forget(); show(back); return; }
    if (r == 0) { nothing(); return; }
    show(BUSY);
    take_sound();
    if (!blocks) { nothing(); return; }
    if (up == U_IDLE) speech_begin();                          // (it failed meanwhile: again)
}
static void again(void)                                         // Try again
{
    trouble = T_NONE;
    if (wordsN) { done(); return; }
    speech_begin();
    show(BUSY);
}

// ----- the list: the notes, or a note's lines -----
enum { R_NEW, R_HELD, R_NOTE, R_INFO, R_TEXT, R_ADD };
static struct { uint8_t kind; int16_t at; } rows[64];           // at: the note's slot, or the first line
static int nrows, nlines, perRow;
static struct { uint16_t at, n; } lines[240];                   // the open note's, wrapped
#define LINE_H 40.0f

static const char *doc_words(void)                              // why the files wait, short
{
    return docTrouble == T_ASK ? "Allow it on your phone" : docTrouble == T_DENIED ? "No access on your phone"
         : docTrouble == T_UNAVAILABLE ? "Choose a folder on phone" : docTrouble == T_OLD ? "Update FMC Companion" : "Waiting for your phone";
}
static int info(char *b)
{
    int n = put(b, 0, "Not all on your phone yet. ");
    return put(b, n, docTrouble == T_ASK ? "Allow it in FMC Companion." : docTrouble == T_DENIED ? "Turn on Documents for Notes in FMC Companion."
                   : docTrouble == T_UNAVAILABLE ? "Choose a folder for Notes in FMC Companion." : docTrouble == T_OLD ? "Update FMC Companion." : "Open FMC Companion.");
}
static void row(int kind, int at, int h, int *hs) { rows[nrows].kind = (uint8_t)kind; rows[nrows].at = (int16_t)at; hs[nrows++] = h; }
static void rows_build(int top)                                 // top: the row to begin at, -1: where it is
{
    int hs[64];
    nrows = 0;
    if (view == LIST) {
        int8_t order[SLOTS];
        int n = 0;
        for (int i = 0; i < SLOTS; i++) {                       // the last changed first
            if (!N[i].used || (N[i].h.flags & DELETED)) continue;
            int k = n++;
            for (; k && N[order[k - 1]].h.changed < N[i].h.changed; k--) order[k] = order[k - 1];
            order[k] = (int8_t)i;
        }
        int kept = blocks || wordsN;
        if (n || kept) row(kept ? R_HELD : R_NEW, 0, kept ? -104 : -92, hs);   // (the headers' width: it fits the glass at the top)
        for (int i = 0; i < n && nrows < 63; i++) row(R_NOTE, order[i], 112, hs);
        if (n && docTrouble && waiting()) row(R_INFO, 0, 108, hs);
        fig_edge_button("New note", nrows ? 0 : 8, 0);
    } else if (view == NOTE) {
        nlines = 0;
        for (int at = 0; at < O.h.len && nlines < 240; nlines++) {
            int n = fit(FIG_T_BODY_LARGE, O.text, O.h.len, at, TEXT_W);
            lines[nlines].at = (uint16_t)at; lines[nlines].n = (uint16_t)n;
            for (at += n; at < O.h.len && O.text[at] == ' '; at++) { }
            if (at < O.h.len && O.text[at] == '\n') at++;
        }
        perRow = nlines > 120 ? 4 : 2;                          // (the list puts 8 px between rows)
        row(R_TEXT, nlines, 8, hs);                             // (a little air: the first line rests at full size)
        for (int i = 0; i < nlines; i += perRow) row(R_TEXT, i, (int)(LINE_H * (nlines - i < perRow ? nlines - i : perRow)) - 8, hs);
        row(R_ADD, 0, 92, hs);                                  // (a card's row: the list ends it inside the glass)
    }
    fig_list(hs, nrows * 4, top);
}

static void show(int v)
{
    char b[32];
    view = v;
    static const char *const EDGE[] = { "", "", "", "Cancel", "Try again", "Start" };
    fig_edge_button(EDGE[v], LEN(EDGE[v]), 0);
    if (v == LIST) fig_top_bar(FIG_S("Notes"), FIG_I_LIST, 0);
    else if (v == NOTE) fig_top_bar(b, put_when(b, O.h.changed, 1), FIG_I_EDIT, 0);
    else if (v == FAILED) fig_top_bar(FIG_S("Recording"), FIG_I_INFO, 0);
    else fig_top_bar("", 0, 0, 0);
    fig_swipe_content(v != LIST);                               // (from elsewhere a swipe right goes back to the list: drag)
    fig_keep_on(v == REC || v == BUSY);
    rows_build(0);
}

FIG_EXPORT(enter) void enter(void)
{
    if (!loaded) load();
    if (recording) { recording = 0; if (!blocks) forget(); }    // the system stopped it with the screen: what there is
    job = J_NONE; docWait = 2; docAt = 0;
    settings_begin();
    if (wordsN) { show(FAILED); return; }
    if (blocks) { speech_begin(); show(BUSY); return; }
    forget();
    show(LIST);
}

FIG_EXPORT(step) void step(float dt)
{
    (void)dt;
    uint8_t m[FIG_PHONE_MSG];
    double t = fig_now();
    for (int k = 0, n; k < 8 && (n = fig_phone_recv(m, sizeof m)) > 0; k++) take(m, n);
    if (blocks || recording) take_sound();
    if (recording) {
        float v = fig_mic_level();
        if (v < 0) { recording = 0; show(BUSY); if (up == U_IDLE) speech_begin(); }       // the system stopped it
        else if (blocks >= room || t - recAt >= 30.2 || (blocks && t - grewAt > 2)) rec_stop(1);   // as long as it gets
        else if (!blocks && t - recAt > 5) { rec_stop(0); fig_confirm(0, FIG_S("No sound came")); }
        else if (t >= barAt) {
            barAt = t + 0.08;
            memmove(shown + 1, shown, sizeof shown - sizeof shown[0]);
            shown[0] = roundf(v * 8) / 8;
        }
    }
    if (job != J_NONE && job != J_SPEECH && t >= due) { if (job >= J_CREATE) doc_later(T_SILENT); else job = J_NONE; }
    if (view == FAILED && blocks && up == U_IDLE && (trouble == T_ASK || trouble == T_SILENT) && t >= upAt) speech_begin();
    speech_step(t);
    if (up == U_IDLE) settings_step(t);
    doc_step(t);
    if (wiping) {
        int n = 0;
        for (int i = 0; i < SLOTS && n < 4; i++) if (N[i].used && !(N[i].h.flags & DELETED)) {
            if (!erase(i)) { wiping = 0; fig_confirm(0, FIG_S("Couldn\u2019t delete all")); break; }
            n++;
        }
        if (!live) { wiping = 0; fig_confirm(1, FIG_S("All deleted")); }
        rows_build(-1);
    }
}

// ----- drawing -----
/// The microphone (the SDK has no icon for it), s high round (cx, cy).
static void mic(float cx, float cy, float s, int c)
{
    float w = s * 0.085f;
    fig_fill_rrect(cx - s * 0.16f, cy - s * 0.48f, s * 0.32f, s * 0.6f, s * 0.16f, c, 1);
    fig_arc(cx, cy - s * 0.04f, s * 0.29f, w, 0, 180, c, 1);
    fig_line(cx, cy + s * 0.27f, cx, cy + s * 0.44f, w, c, 1);
}
#define CX_NO 112.0f                                            // the built-in Notes' recorder: ×, the level, ✓
#define CX_OK 354.0f
#define CY_REC 188.0f
static void message(const char *title, const char *more)
{
    fig_fill_circle(233, 128, 44, FIG_C_PRIMARY_CONTAINER, 1);
    mic(233, 128, 48, FIG_C_ON_PRIMARY_CONTAINER);
    fig_text(FIG_T_TITLE_LARGE, title, LEN(title), 233, 204, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
    fig_text_box(FIG_T_BODY_MEDIUM, more, LEN(more), 48, 230, 370, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
}
static int put_length(char *b, int n, int s) { return put2(b, put(b, putn(b, n, s / 60), ":"), s % 60); }

FIG_EXPORT(draw) void draw(void)
{
    static const char *const T[][2] = {
        [T_NONE] = { "Not sent yet", "Tap Try again." },
        [T_ASK] = { "Allow speech", "Answer FMC Companion on your phone." },
        [T_DENIED] = { "No access", "Turn on Speech transcription for Notes in FMC Companion." },
        [T_UNAVAILABLE] = { "No words yet", "Your phone can\u2019t turn speech into text now." },
        [T_SILENT] = { "No answer", "Open FMC Companion on your phone." },
        [T_OLD] = { "No speech yet", "Update FMC Companion on your phone." },
        [T_LOST] = { "Didn\u2019t arrive", "The phone didn\u2019t get the whole recording." },
        [T_STORE] = { "Not saved", "The watch couldn\u2019t write the note." },
        [T_FULL] = { "No room", "Delete a note you don\u2019t need, then try again." },
    };
    char b[64];
    double t = fig_now();
    if (view == LIST && !nrows) message("No notes yet", "Say one, and your phone turns it into text.");
    if (view == MIC) message("Microphone", "Allow it, then tap Start. Said no? Settings, Apps, Notes.");
    if (view == FAILED) {
        fig_icon(trouble == T_ASK || trouble == T_DENIED ? FIG_I_LOCK : trouble >= T_STORE ? FIG_I_INFO : FIG_I_REFRESH, 233, 102, 36, FIG_C_PRIMARY, 1);
        fig_text(FIG_T_TITLE_LARGE, T[trouble][0], LEN(T[trouble][0]), 233, 148, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
        fig_text_box(FIG_T_BODY_MEDIUM, T[trouble][1], LEN(T[trouble][1]), 38, 174, 390, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1);
        int n = wordsN ? put(b, 0, "Text") : put_length(b, 0, (blocks * SAMPLES + 4000) / 8000);
        n = put(b, n, " kept while Notes is open");
        fig_text(FIG_T_BODY_SMALL, b, n, 233, 306, FIG_ALIGN_MIDDLE, FIG_C_PRIMARY, 1);
    }
    if (view == REC) {
        for (int i = 0; i < 2; i++) {
            float x = i ? CX_OK : CX_NO;
            fig_fill_circle(x, CY_REC, 48, i ? FIG_C_PRIMARY : FIG_C_SURFACE_CONTAINER_HIGH, 1);
            if (held == i + 1) fig_fill_circle(x, CY_REC, 48, i ? FIG_C_ON_PRIMARY : FIG_C_ON_SURFACE, 0.1f);
            fig_icon(i ? FIG_I_CHECK : FIG_I_CLOSE, x, CY_REC, 40, i ? FIG_C_ON_PRIMARY : FIG_C_ON_SURFACE, 1);
        }
        for (int i = 0; i < 9; i++) {                           // the newest in the middle
            float h = 10 + shown[(i < 4 ? 4 - i : i - 4) * 2] * 54;
            fig_fill_rrect(233 - 56 + i * 14 - 3, CY_REC - h / 2, 6, h, 3, FIG_C_ON_SURFACE, 1);
        }
        int s = (int)(t - recAt);
        fig_text(FIG_T_NUMERAL_LARGE, b, put_length(b, 0, s > 30 ? 30 : s), 233, 292, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
        const char *w = s >= 20 ? "of 0:30" : appendTo >= 0 ? "Add to the note" : "New note";
        fig_text(FIG_T_BODY_MEDIUM, w, LEN(w), 233, 350, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
    }
    if (view == BUSY) {
        int send = up <= U_SEND;
        const char *w = send ? "Sending" : "Transcribing", *m = send ? "to your phone" : "on your phone";
        fig_fill_circle(233, 160, 44, FIG_C_PRIMARY_CONTAINER, 1);
        mic(233, 160, 48, FIG_C_ON_PRIMARY_CONTAINER);
        fig_arc(233, 160, 62, 8, 0, 360, FIG_C_TRACK, 1);
        if (!send) { float a = (float)((int)(t * 8) % 12) * 30; fig_arc(233, 160, 62, 8, a, a + 80, FIG_C_PRIMARY, 1); }
        else if (sent) fig_arc(233, 160, 62, 8, -90, -90 + 360.0f * (float)(sent * 48 / blocks) / 48, FIG_C_PRIMARY, 1);
        fig_text(FIG_T_TITLE_LARGE, w, LEN(w), 233, 262, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE, 1);
        fig_text(FIG_T_BODY_MEDIUM, m, LEN(m), 233, 300, FIG_ALIGN_MIDDLE, FIG_C_ON_SURFACE_VARIANT, 1);
    }
}

FIG_EXPORT(list_row) void list_row(int i, float w, float h, float r, int pressed)
{
    if (i < 0 || i >= nrows) return;
    int k = rows[i].kind, at = rows[i].at, n;
    char b[160];
    if (k == R_TEXT) {
        for (int l = at; l < at + perRow && l < nlines; l++)
            fig_text(FIG_T_BODY_LARGE, O.text + lines[l].at, lines[l].n, PAD, (float)(l - at) * LINE_H - 2, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
        return;
    }
    if (k == R_INFO) { n = info(b); fig_text_box(FIG_T_BODY_SMALL, b, n, PAD, 10, w - 2 * PAD, 3, FIG_ALIGN_CENTER, FIG_C_ON_SURFACE_VARIANT, 1); return; }
    if (k == R_NEW || k == R_ADD) {
        const char *s = k == R_NEW ? "New note" : "Add by voice";
        int on = k == R_NEW ? FIG_C_ON_PRIMARY : FIG_C_ON_SURFACE;
        fig_fill_rrect((w - 320) / 2, 0, 320, h, h / 2, k == R_NEW ? FIG_C_PRIMARY : FIG_C_SURFACE_CONTAINER_HIGH, 1);
        if (pressed) fig_fill_rrect((w - 320) / 2, 0, 320, h, h / 2, on, 0.1f);
        float x = (w - 36 - 12 - fig_text_width(FIG_T_LABEL_MEDIUM, s, LEN(s))) / 2;
        mic(x + 18, h / 2, 38, on);
        fig_text(FIG_T_LABEL_MEDIUM, s, LEN(s), x + 48 + fig_text_width(FIG_T_LABEL_MEDIUM, s, LEN(s)) / 2, h / 2, FIG_ALIGN_MIDDLE, on, 1);
        return;
    }
    if (k == R_HELD) r = h / 2;
    fig_fill_rrect(0, 0, w, h, r, k == R_HELD ? FIG_C_PRIMARY_CONTAINER : FIG_C_SURFACE_CONTAINER, 1);
    if (pressed) fig_fill_rrect(0, 0, w, h, r, FIG_C_ON_SURFACE, 0.1f);
    if (k == R_HELD) {
        fig_text(FIG_T_TITLE_MEDIUM, FIG_S("Not text yet"), w / 2, 34, FIG_ALIGN_MIDDLE, FIG_C_ON_PRIMARY_CONTAINER, 1);
        fig_text(FIG_T_BODY_MEDIUM, FIG_S("Tap to try again"), w / 2, 70, FIG_ALIGN_MIDDLE, FIG_C_ON_PRIMARY_CONTAINER, 0.8f);
        return;
    }
    const char *p = N[at].pre;
    int cut = N[at].cut, len = N[at].n;
    fig_text(FIG_T_TITLE_MEDIUM, p, cut, PAD, 20, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE, 1);
    float right = PAD;
    if (copyOn) {                                               // on the phone, or on its way
        fig_icon(N[at].h.synced == N[at].h.ver ? FIG_I_CHECK : FIG_I_TIMELAPSE, w - PAD - 12, 76, 24, FIG_C_ON_SURFACE_VARIANT, 1);
        right += 34;
    }
    n = put_when(b, N[at].h.changed, 0);
    fig_text(FIG_T_BODY_MEDIUM, b, n, PAD, 60, FIG_ALIGN_LEFT, FIG_C_PRIMARY, 1);
    float x = PAD + fig_text_width(FIG_T_BODY_MEDIUM, b, n) + 12;
    while (cut < len && (p[cut] == ' ' || p[cut] == '\n')) cut++;
    for (n = 0; cut + n < len; n++) b[n] = p[cut + n] == '\n' ? ' ' : p[cut + n];
    if (n) fig_text_box(FIG_T_BODY_MEDIUM, b, N[at].h.len > len ? put(b, n, "\u2026") : n, x, 60, w - right - x, 1, FIG_ALIGN_LEFT, FIG_C_ON_SURFACE_VARIANT, 1);
}

// ----- the hand -----
static void to_list(void) { cur = -1; speech_cancel(); show(LIST); }
FIG_EXPORT(list_tap) void list_tap(int i)
{
    if (i < 0 || i >= nrows) return;
    int k = rows[i].kind, at = rows[i].at;
    if (k == R_TEXT || k == R_INFO) return;
    fig_sfx(FIG_SFX_CLICK);
    if (k == R_NOTE) { if (open_note(at)) show(NOTE); else fig_confirm(0, FIG_S("Couldn\u2019t read it")); }
    else if (k == R_HELD) show(FAILED);
    else rec_start(k == R_ADD ? cur : -1);
}
static int circle_at(float x, float y) { return hypotf(x - CX_NO, y - CY_REC) < 60 ? 1 : hypotf(x - CX_OK, y - CY_REC) < 60 ? 2 : 0; }
FIG_EXPORT(press) void press(float x, float y, int down) { held = down && view == REC ? circle_at(x, y) : 0; }
FIG_EXPORT(tap) void tap(float x, float y)
{
    int c = view == REC ? circle_at(x, y) : 0;
    if (!c) return;
    rec_stop(c == 2);
    fig_sfx(FIG_SFX_CLICK);
}
FIG_EXPORT(edge_tap) void edge_tap(void)
{
    fig_sfx(FIG_SFX_CLICK);
    if (view == LIST) rec_start(-1);
    else if (view == MIC) rec_start(appendTo);
    else if (view == BUSY) { forget(); show(back); }
    else if (view == FAILED) again();
}
FIG_EXPORT(top_press) int top_press(void)                       // while it listens: done
{
    if (!recording) return 0;
    rec_stop(1);
    return 1;
}
FIG_EXPORT(drag) int drag(int phase, int axis, float dx, float dy, float v)
{
    (void)dy;
    if (view == LIST) return 0;
    if (phase == FIG_DRAG_BEGIN) return !axis;
    if (phase == FIG_DRAG_END && (dx > 120 || v > 600) && (view == NOTE || view == FAILED || view == MIC)) to_list();
    return 1;
}

// ----- the blind under the top bar's button -----
enum { M_MAIN, M_SETTINGS, M_ALL, M_ONE };
FIG_EXPORT(menu_count) int menu_count(int m) { return m == M_MAIN ? view == NOTE && copyOn ? 3 : 2 : m == M_SETTINGS ? live ? 4 : 3 : 2; }
FIG_EXPORT(menu_item) int menu_item(int m, int i)
{
    char b[48];
    int n;
    if (m == M_ALL || m == M_ONE) {
        if (i) { fig_menu_row(FIG_S("Delete"), FIG_S(""), FIG_I_CLOSE); return FIG_ROW_ACTION; }
        if (m == M_ALL) { n = put(b, putn(b, 0, live), live == 1 ? " note" : " notes"); fig_menu_row(b, n, FIG_S("They can\u2019t come back"), 0); }
        else fig_menu_row(FIG_S("This note"), FIG_S("It can\u2019t come back"), 0);
        return FIG_ROW_INFO;
    }
    if (m == M_SETTINGS) {
        if (i == 0) {                                           // (its rows are read when it opens: no state in words here)
            fig_menu_row(FIG_S("Copy to phone"), FIG_S("As files, one way"), 0);
            return FIG_ROW_SWITCH | (copyOn ? FIG_ROW_ON : 0);
        }
        if (i == 1) {
            int used = 0;
            for (int k = 0; k < SLOTS; k++) if (N[k].used) used += HEAD + N[k].h.len;
            char c[24];
            n = put(b, putn(b, 0, live), live == 1 ? " note of 50" : " notes of 50");
            fig_menu_row(b, n, c, used < 1024 ? put(c, putn(c, 0, used), " bytes") : put(c, putn(c, 0, (used + 512) / 1024), " KB"), 0);
            return FIG_ROW_INFO;
        }
        if (i == 2) { fig_menu_row(FIG_S("Dictation"), FIG_S("In your phone\u2019s language"), 0); return FIG_ROW_INFO; }
        fig_menu_row(FIG_S("Delete all notes"), FIG_S(""), FIG_I_CLOSE);
        return FIG_ROW_OPENS(M_ALL) | FIG_ROW_APART;
    }
    if (view == NOTE) {
        if (i == 0) { fig_menu_row(FIG_S("Add by voice"), FIG_S(""), FIG_I_ADD); return FIG_ROW_ACTION; }
        if (i == 1 && copyOn) {
            const char *s = O.h.synced == O.h.ver ? "On your phone" : docTrouble ? doc_words() : "Copying";
            fig_menu_row(FIG_S("Copy"), s, LEN(s), 0);
            return FIG_ROW_INFO;
        }
        fig_menu_row(FIG_S("Delete note"), FIG_S(""), FIG_I_CLOSE);
        return FIG_ROW_OPENS(M_ONE) | FIG_ROW_APART;
    }
    if (view == FAILED) {
        if (i == 0) { fig_menu_row(FIG_S("Try again"), FIG_S(""), FIG_I_REFRESH); return FIG_ROW_ACTION; }
        fig_menu_row(FIG_S("Delete recording"), FIG_S(""), FIG_I_CLOSE);
        return FIG_ROW_ACTION | FIG_ROW_APART;
    }
    if (i == 0) { fig_menu_row(FIG_S("New note"), FIG_S(""), FIG_I_ADD); return FIG_ROW_ACTION; }
    fig_menu_row(FIG_S("Settings"), FIG_S(""), FIG_I_SETTINGS);
    return FIG_ROW_OPENS(M_SETTINGS) | FIG_ROW_APART;
}
FIG_EXPORT(menu_pick) void menu_pick(int m, int i)
{
    if (m == M_SETTINGS && i == 0) {
        save_int("copyNew", 1);
        set_copy(!copyOn);
        setTodo = J_PUT; setAt = 0; setWait = 3;
    } else if (m == M_ALL && i == 1) wiping = 1;
    else if (m == M_ONE && i == 1) {
        int ok = cur >= 0 && erase(cur);
        docAt = 0;
        to_list();
        if (ok) fig_confirm(1, FIG_S("Deleted")); else fig_confirm(0, FIG_S("Couldn\u2019t delete it"));
    } else if (m == M_MAIN && view == FAILED) { if (i) { forget(); to_list(); } else again(); }
    else if (m == M_MAIN && i == 0) rec_start(view == NOTE ? cur : -1);
}
