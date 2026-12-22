// `figos-host wasm-test` (make test): installed apps (sys/wasm_apps.c, design/os/installable-apps.md). The install
// path through a power cut at every step (after each transaction of chunks, after the manifest, after an uninstall's
// first record), each followed by a restart: a half-written app is never listed or run, a cut reinstall keeps the old
// version working, nothing is left behind, flash damage is caught by the CRC. Then the sandbox: a module that writes
// outside its memory, hands the OS a bad pointer or never returns traps, and the OS goes on.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "figos.h"
#include "fig_wasm.h"
#include "fig_perm_int.h"
#include "esp_rom_crc.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

void fig__wasm_test_reboot(void);
int fig__wasm_test_call(const char *id, const char *fn);
bool fig__wasm_test_damaged(const char *id);
bool fig__wasm_test_open(const char *id);
bool fig__wasm_test_loaded(const char *id);
bool fig__wasm_test_nomem(const char *id);
int fig__wasm_test_keys(const char *prefix);
void fig__wasm_test_damage(const char *id, int chunk);
uint32_t fig__wasm_test_version(const char *id);
void fig__wasm_test_old_manifest(const char *id);

static int cutAt = -1;                     // the step the power goes at (-1: never)
bool fig__wasm_cut(int step) { if (cutAt >= 0 && step >= cutAt) { cutAt = -1; return true; } return false; }

static uint8_t *slurp(const char *rel, uint32_t *n)
{
    char p[1024];
    const char *root = getenv("FIGOS");
    snprintf(p, sizeof p, "%s/%s", root ? root : "../..", rel);
    FILE *f = fopen(p, "rb");
    if (!f) { printf("FAIL wasm-test: can't read %s\n", p); return NULL; }
    fseek(f, 0, SEEK_END); long k = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)k);
    *n = (uint32_t)fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
/// The console's install in pieces, as the board's host sends it (`app begin SIZE CRC [VERSION]`, `app data`…, `app end`),
/// then the frame loop's turn.
static void console_install(const uint8_t *b, uint32_t n, const char *version)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char line[600];
    snprintf(line, sizeof line, "begin %lu %08lx%s%s", (unsigned long)n, (unsigned long)esp_rom_crc32_le(0, b, n),
             version ? " " : "", version ? version : "");
    fig__wasm_console(line, NULL);
    for (uint32_t off = 0; off < n; off += 360) {
        int k = snprintf(line, sizeof line, "data %lu ", (unsigned long)off);
        for (uint32_t i = off; i < off + 360 && i < n; i += 3) {
            uint32_t v = (uint32_t)b[i] << 16 | (i + 1 < n ? (uint32_t)b[i + 1] << 8 : 0) | (i + 2 < n ? b[i + 2] : 0);
            line[k++] = A[v >> 18 & 63]; line[k++] = A[v >> 12 & 63];
            line[k++] = i + 1 < n ? A[v >> 6 & 63] : '=';
            line[k++] = i + 2 < n ? A[v & 63] : '=';
        }
        line[k] = 0;
        fig__wasm_console(line, NULL);
    }
    fig__wasm_console("end", NULL);
    fig__wasm_frame();
}
static bool listed(const char *id) { for (int i = 0; i < fig_app_count(); i++) if (!strcmp(fig_app_at(i)->id, id)) return true; return false; }

int wasm_test(void)
{
    uint32_t n1, n2, nt, nc;
    uint8_t *v1 = slurp("tools/wasm/test/big1.wasm", &n1), *v2 = slurp("tools/wasm/test/big2.wasm", &n2);
    uint8_t *tally = slurp("wasm-apps/tally/tally.wasm", &nt), *crash = slurp("wasm-apps/crash/crash.wasm", &nc);
    if (!v1 || !v2 || !tally || !crash) return 1;
    int chunks = (int)((n1 + 3967) / 3968);
    char id[24];

    // no memory, at every point it can run out (the runtime's own start too: nothing has run yet): said as that, never
    // as a bad module, and the next try with room works
    {
        extern void host_heap_pools(double, double, double), host_heap_pools_off(void);
        fig__wasm_test_reboot();
        const char *why = "";
        int refused = 0, starved = 0, v = -1;
        for (int kb = 0; why && kb < 4096; kb += 2) {
            host_heap_pools(1024, kb, 1024);
            why = fig__wasm_install(v1, n1, 0, id, sizeof id);
            host_heap_pools_off();
            if (why) { refused++; CHECK(strstr(why, "memory") && !strstr(why, "256 KB"), "install with %d KB: %s", kb, why); }
        }
        CHECK(!why && refused > 1, "installed once there was room (%d refusals)", refused);
        extern void host_alloc_fail(int pool, int n);
        host_alloc_fail(1, 1);                       // short once: the text cache goes and it installs
        CHECK(!(why = fig__wasm_install(v1, n1, 0, id, sizeof id)), "install after one failed allocation: %s", why);
        fig__wasm_test_reboot();
        for (int kb = 0; v < 0 && kb < 4096; kb += 2) {
            host_heap_pools(1024, kb, 1024);
            v = fig__wasm_test_call("big", "version");
            host_heap_pools_off();
            if (v < 0) { starved++; CHECK(fig__wasm_test_nomem("big") && !fig__wasm_test_damaged("big"), "opened with %d KB: no memory, not damaged", kb); }
        }
        CHECK(v / 100 == 1 && starved > 1 && !fig__wasm_test_nomem("big"), "it runs once there's room (%d tries)", starved);
        fig__wasm_uninstall("big");
    }

    // a plain install, then a restart: listed, and it runs
    fig__wasm_test_reboot();
    CHECK(!fig__wasm_install(v1, n1, 0, id, sizeof id), "install");
    CHECK(listed("big") && fig__wasm_count() == 1, "listed after install");
    fig__wasm_test_reboot();
    CHECK(listed("big") && fig__wasm_test_call("big", "version") / 100 == 1, "runs after a restart");
    CHECK(fig__wasm_test_keys("c.") == chunks, "its %d chunks (%d)", chunks, fig__wasm_test_keys("c."));
    CHECK(!fig__wasm_uninstall("big") && !listed("big") && fig__wasm_test_keys("") == 0, "uninstalled: nothing left");

    // a first install cut at every step: never listed, nothing left after the restart
    for (int step = 1; step <= chunks + 1; step++) {
        cutAt = step <= chunks ? step : 1000;     // after the transaction holding chunk `step`, or after the manifest
        const char *why = fig__wasm_install(v1, n1, 0, id, sizeof id);
        CHECK(why != NULL, "cut at %d: the install says so", step);
        fig__wasm_test_reboot();
        bool whole = step > chunks;               // the manifest was written: it is installed
        CHECK(listed("big") == whole, "cut at %d: listed %d", step, listed("big"));
        CHECK(fig__wasm_test_keys("c.") == (whole ? chunks : 0), "cut at %d: %d chunks left", step, fig__wasm_test_keys("c."));
        if (whole) { CHECK(fig__wasm_test_call("big", "version") / 100 == 1, "cut after the manifest: runs"); fig__wasm_uninstall("big"); }
    }

    // a reinstall (version 2 over 1) cut at every step: the old version runs, or the new one; never neither
    CHECK(!fig__wasm_install(v1, n1, 0, id, sizeof id), "install v1");
    for (int step = 1; step <= chunks + 1; step++) {
        cutAt = step <= chunks ? step : 1000;
        fig__wasm_install(v2, n2, 0, id, sizeof id);
        fig__wasm_test_reboot();
        int v = fig__wasm_test_call("big", "version") / 100;
        CHECK(listed("big") && v == (step > chunks ? 2 : 1), "reinstall cut at %d: version %d", step, v);
        CHECK(fig__wasm_test_keys("c.") == chunks, "reinstall cut at %d: %d chunks (one version's)", step, fig__wasm_test_keys("c."));
        if (step > chunks) { fig__wasm_install(v1, n1, 0, id, sizeof id); }   // back to v1 for the next step
    }
    CHECK(!fig__wasm_install(v2, n2, 0, id, sizeof id) && fig__wasm_test_call("big", "version") / 100 == 2, "an update, uncut");
    CHECK(fig__wasm_test_keys("c.") == chunks, "the update left one version's chunks");

    // an uninstall cut after its first record: gone, and the restart sweeps the rest. Its data and settings went
    // before it was unlisted, so an app installed again under its id starts empty
    {
        const fig_app_t *a = fig__app_any("big");
        int one = 1;
        CHECK(a && fig_store_put(a, "kept", &one, sizeof one) == FIG_OK && fig_settings_set(a, "kept", "1"), "data and a setting written");
    }
    cutAt = 1001;
    fig__wasm_uninstall("big");
    fig__wasm_test_reboot();
    CHECK(!listed("big") && fig__wasm_test_keys("") == 0, "uninstall cut: not listed, %d keys left", fig__wasm_test_keys(""));
    CHECK(!fig__wasm_install(v1, n1, 0, id, sizeof id), "installed again after the cut uninstall");
    {
        const fig_app_t *a = fig__app_any("big");
        int got = 0, len = 0;
        char v[8] = "";
        CHECK(a && fig_store_get(a, "kept", &got, sizeof got, &len) == FIG_ERR_NOT_FOUND, "uninstall cut: its data is gone");
        CHECK(a && !fig_settings_get(a, "kept", v, sizeof v), "uninstall cut: its settings are gone");
    }
    fig__wasm_uninstall("big");

    // damage on the flash: listed, never run
    CHECK(!fig__wasm_install(v1, n1, 0, id, sizeof id), "install");
    fig__wasm_test_damage("big", 2);
    fig__wasm_test_reboot();
    CHECK(listed("big") && fig__wasm_test_call("big", "version") == -1 && fig__wasm_test_damaged("big"), "a damaged module isn't run");
    CHECK(!fig__wasm_install(v1, n1, 0, id, sizeof id) && fig__wasm_test_call("big", "version") / 100 == 1, "installed again: it runs");
    fig__wasm_uninstall("big");

    // the version: kept with the app through a restart and an update; 0 when none is given (the console's `app begin`
    // without one); a manifest written before the version (an older figOS) still loads, as version 0
    CHECK(!fig__wasm_install(v1, n1, 1u << 20 | 2u << 10 | 3u, id, sizeof id), "install with a version");
    fig__wasm_test_reboot();
    CHECK(fig__wasm_test_version("big") == (1u << 20 | 2u << 10 | 3u), "its version after a restart (%lu)", (unsigned long)fig__wasm_test_version("big"));
    CHECK(!fig__wasm_install(v2, n2, 2u << 20, id, sizeof id) && fig__wasm_test_version("big") == 2u << 20, "an update takes its version");
    fig__wasm_test_old_manifest("big");
    fig__wasm_test_reboot();
    CHECK(listed("big") && fig__wasm_test_version("big") == 0 && fig__wasm_test_call("big", "version") / 100 == 2, "an old manifest: listed, runs, version 0");
    CHECK(!fig__wasm_install(v1, n1, 0, id, sizeof id) && fig__wasm_test_version("big") == 0, "an update without a version: 0");
    console_install(v2, n2, "2098179");
    CHECK(fig__wasm_test_version("big") == 2098179 && fig__wasm_test_call("big", "version") / 100 == 2, "app begin SIZE CRC VERSION (%lu)", (unsigned long)fig__wasm_test_version("big"));
    console_install(v1, n1, NULL);
    CHECK(fig__wasm_test_version("big") == 0 && fig__wasm_test_call("big", "version") / 100 == 1, "app begin SIZE CRC: version 0");
    fig__wasm_console("list", NULL);
    fig__wasm_frame();
    fig__wasm_uninstall("big");
    CHECK(fig__wasm_test_keys("") == 0, "versions: nothing left");

    // refusals: not a module, no manifest, a built-in app's id, too big
    CHECK(fig__wasm_install((const uint8_t *)"hello", 5, 0, id, sizeof id) != NULL, "not a module");
    uint8_t bare[8] = { 0, 'a', 's', 'm', 1, 0, 0, 0 };
    CHECK(fig__wasm_install(bare, 8, 0, id, sizeof id) != NULL, "no manifest");
    CHECK(fig__wasm_install(v1, FIG_WASM_SIZE_MAX + 1, 0, id, sizeof id) != NULL, "too big");
    uint8_t *cut = malloc(n1);
    memcpy(cut, v1, n1);
    CHECK(fig__wasm_install(cut, n1 / 2, 0, id, sizeof id) != NULL, "a module cut in half");
    free(cut);
    uint32_t nb;
    uint8_t *badsig = slurp("tools/wasm/test/badsig.wasm", &nb);
    CHECK(badsig && fig__wasm_install(badsig, nb, 0, id, sizeof id) != NULL, "an export with the wrong signature");
    free(badsig);
    CHECK(fig__wasm_test_keys("") == 0, "refusals wrote nothing");
    // the phone's services: an app can't say it's another one, and only the one that shows may ask
    uint8_t *ph = slurp("tools/wasm/test/phone.wasm", &nb);
    CHECK(ph && !fig__wasm_install(ph, nb, 0, id, sizeof id) && fig__wasm_test_call("phone", "probe") == 1, "phone_send's refusals");
    fig__wasm_uninstall("phone");
    free(ph);

    // the sandbox: the bad app's three faults are traps; the OS and the other app go on
    CHECK(!fig__wasm_install(tally, nt, 0, id, sizeof id) && !fig__wasm_install(crash, nc, 0, id, sizeof id), "tally and crash");
    CHECK(fig__wasm_count() == 2, "two installed");
    fig__wasm_test_reboot();
    CHECK(listed("tally") && listed("crash"), "both listed after a restart");

    fig__wasm_uninstall("tally"); fig__wasm_uninstall("crash");

    // every slot: FIG_WASM_MAX apps (tally under other ids of the same length), through a restart, each with its own
    // trampolines and data; the next one is refused, an update isn't, and a removed one's slot is free again
    {
        uint8_t *at = NULL;
        for (uint32_t i = 0; i + 8 < nt && !at; i++) if (!memcmp(tally + i, "id=tally", 8)) at = tally + i + 3;
        CHECK(at != NULL, "tally's id in its manifest");
        char nm[8];
        for (int i = 0; at && i < FIG_WASM_MAX; i++) {
            snprintf(nm, sizeof nm, "app%02d", i);
            memcpy(at, nm, 5);
            const char *why = fig__wasm_install(tally, nt, 0, id, sizeof id);
            CHECK(!why && !strcmp(id, nm), "install %s: %s", nm, why ? why : id);
            const fig_app_t *a = fig__app_any(nm);
            CHECK(a && fig_store_put(a, "n", &i, sizeof i) == FIG_OK, "%s: its data", nm);
        }
        fig__wasm_test_reboot();
        CHECK(fig__wasm_count() == FIG_WASM_MAX, "%d installed after a restart", fig__wasm_count());
        for (int i = 0; at && i < FIG_WASM_MAX; i++) {
            snprintf(nm, sizeof nm, "app%02d", i);
            const fig_app_t *a = fig__app_any(nm);
            int got = -1, len = 0;
            CHECK(a && listed(nm) && fig_store_get(a, "n", &got, sizeof got, &len) == FIG_OK && got == i, "%s after a restart: its data %d", nm, got);
            for (int k = 0; a && k < fig_app_count(); k++) {
                const fig_app_t *o = fig_app_at(k);
                CHECK(o == a || !fig__wasm_is(o) || (o->on_open != a->on_open && o->on_frame != a->on_frame), "%s and %s share callbacks", nm, o->id);
            }
        }
        if (at) memcpy(at, "app99", 5);
        CHECK(fig__wasm_install(tally, nt, 0, id, sizeof id) != NULL && !listed("app99"), "one more is refused");
        if (at) memcpy(at, "app31", 5);
        CHECK(!fig__wasm_install(tally, nt, 0, id, sizeof id), "an update when full");
        // a permission goes with the app: not to the next one in its slot, nor to an app installed again under its id
        const fig_app_t *seven = fig__app_any("app07");
        fig__perm_set(seven, FIG_PERM_HEALTH, FIG_PERM_ALLOWED);
        CHECK(fig_permission(seven, FIG_PERM_HEALTH) == FIG_PERM_ALLOWED, "app07 allowed");
        CHECK(!fig__wasm_uninstall("app07"), "one removed");
        if (at) memcpy(at, "app99", 5);
        CHECK(!fig__wasm_install(tally, nt, 0, id, sizeof id) && listed("app99"), "its slot is taken again");
        CHECK(fig__app_any("app99") == seven && fig_permission(seven, FIG_PERM_HEALTH) == FIG_PERM_ASK, "app99 in app07's slot isn't allowed what app07 was");
        CHECK(!fig__wasm_uninstall("app99"), "app99 removed");
        if (at) memcpy(at, "app07", 5);
        CHECK(!fig__wasm_install(tally, nt, 0, id, sizeof id) && fig_permission(fig__app_any("app07"), FIG_PERM_HEALTH) == FIG_PERM_ASK, "app07 installed again: asked again");
    }

    // an icon's artwork (FIG_ICON): there from the install, after a restart and an update; gone with the app; a damaged
    // one leaves the glyph, never the app out
    {
        while (fig__wasm_count()) for (int i = 0; i < fig_app_count(); i++) if (fig__wasm_is(fig_app_at(i))) { fig__wasm_uninstall(fig_app_at(i)->id); break; }
        uint32_t nm;
        uint8_t *maze = slurp("wasm-apps/tiltmaze/tiltmaze.wasm", &nm), *at = NULL;
        CHECK(maze && !fig__wasm_install(maze, nm, 0, id, sizeof id), "tiltmaze");
        const fig_app_t *a = fig__app_any("tiltmaze");
        CHECK(a && a->icon_image && a->icon_image->nc == 5 && a->icon_image->disc == 0x2b4c80, "its artwork");
        fig__wasm_test_reboot();
        a = fig__app_any("tiltmaze");
        CHECK(a && a->icon_image && a->icon_image->disc == 0x2b4c80, "its artwork after a restart");
        for (uint32_t i = 0; maze && i + 14 < nm && !at; i++) if (!memcmp(maze + i, "figos_icon", 10)) at = maze + i + 10;
        CHECK(at != NULL, "its section");
        if (at) {
            uint8_t *first = at + 4 + 4 * (at[2] | at[3] << 8);
            first[3] = 255;                              // a picture wider than its disc
            CHECK(!fig__wasm_install(maze, nm, 0, id, sizeof id) && a && !a->icon_image, "a damaged one: the glyph");
            first[3] = 100; at[2] = at[3] = 255;         // more colours than there are
            CHECK(!fig__wasm_install(maze, nm, 0, id, sizeof id) && a && !a->icon_image, "a damaged palette: the glyph");
        }
        CHECK(!fig__wasm_uninstall("tiltmaze"), "tiltmaze removed");
        free(maze);
    }

    // a watch face (face_draw): known from its manifest, before it's ever loaded; the face no more once it's removed
    {
        uint32_t na;
        uint8_t *face = slurp("wasm-apps/analog/analog.wasm", &na);
        CHECK(face && !fig__wasm_install(face, na, 0, id, sizeof id), "analog");
        fig__wasm_test_reboot();
        const fig_app_t *a = fig__app_any("analog"), *t;
        CHECK(a && a->face_draw && !a->face_screen && !a->on_open, "a face after a restart, nothing to open");
        fig_face_app_set(a, true);
        CHECK(a && fig_face_app() == a, "chosen");
        CHECK(!fig__wasm_install(face, na, 0, id, sizeof id) && fig_face_app() == a, "an update keeps it");
        CHECK(!fig__wasm_uninstall("analog") && !fig_face_app(), "removed: the OS's face");
        CHECK(!fig__wasm_install(tally, nt, 0, id, sizeof id) && (t = fig__app_any(id)) && !t->face_draw && t->on_open, "tally is no face, and opens");
        free(face);
    }

    // short of memory, an open unloads the apps that only wait for their time (never one with a frame()), then has room
    {
        while (fig__wasm_count()) for (int i = 0; i < fig_app_count(); i++) if (fig__wasm_is(fig_app_at(i))) { fig__wasm_uninstall(fig_app_at(i)->id); break; }
        static const char *const A[] = { "orbit-rim", "tiles", "pomodoro", "tiltmaze" };
        extern void host_heap_pools(double, double, double), host_heap_pools_off(void);
        char ids[4][24];
        for (int i = 0; i < 4; i++) {
            char p[64];
            uint32_t n;
            snprintf(p, sizeof p, "wasm-apps/%s/%s.wasm", A[i], A[i]);
            uint8_t *b = slurp(p, &n);
            const char *why = b ? fig__wasm_install(b, n, 0, ids[i], sizeof ids[i]) : "no file";
            CHECK(!why, "%s: %s", A[i], why ? why : "");
            free(b);
        }
        for (int i = 0; i < 3; i++) CHECK(fig__wasm_test_open(ids[i]), "%s opens", ids[i]);
        host_heap_pools(1024, 60, 1024);
        CHECK(fig__wasm_test_call(ids[3], "enter") == -1 && fig__wasm_test_nomem(ids[3]), "60 KB: no room for Tilt Maze as it is");
        bool ok = fig__wasm_test_open(ids[3]);
        host_heap_pools_off();
        CHECK(ok && !fig__wasm_test_nomem(ids[3]), "it opens with the idle apps unloaded");
        CHECK(!fig__wasm_test_loaded(ids[0]) && !fig__wasm_test_loaded(ids[1]), "they were");
        CHECK(fig__wasm_test_loaded(ids[2]), "Pomodoro, with a frame(), wasn't");
        for (int i = 0; i < 4; i++) fig__wasm_uninstall(ids[i]);
    }

    printf("wasm-test: %d checks, %d failed\n", checks, fails);
    free(v1); free(v2); free(tally); free(crash);
    return fails ? 1 : 0;
}
