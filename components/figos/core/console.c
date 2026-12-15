// Commands over the USB cable, one a line: for setting the device up from a computer and for checking the screen.
//   shot [panel]               a picture in rows (gfx.c; bin/figos-board shot): a frame drawn for it, or with `panel`
//                              what was sent to the panel, after `panel on`
//   rows <from> <to>           rows of the last shot again
//   set <key> <value>          a setting, kept in flash; "reboot" to use it
//   get <key>                  whether a key is set (never the value of a key console_secret() names)
//   tone                       a short chime from the speaker
//   bench                      time the shape primitives (shapes.c against the old float ones), as @BENCH lines
//   version                    the firmware's version, commit, ESP-IDF and ELF hash, as JSON
//   reboot
#include "fig_os.h"
#include "console.h"
#include "logring.h"
#include "improv.h"

#include <stdio.h>
#include <string.h>

#include "hal/usb_serial_jtag_ll.h"
#include "driver/usb_serial_jtag.h"
#include "pm.h"
#include "fig_version.h"
#include "esp_system.h"
#include <stdlib.h>
#include "gfx.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "settings.h"
#include "shapes.h"

volatile bool console_want_shot;
volatile bool console_poked;
volatile int console_want_rows[2];
volatile bool console_want_tone;

#define MAXCMD 56                         // (a firmware with a large app and the reference apps filled 24, then 32)
static struct { const char *name; fig_console_fn fn; } cmds[MAXCMD];
static int ncmds;
static const char *secrets[8] = { "pass" };
static int nsecrets = 1;

void fig_console_add(const char *name, fig_console_fn fn)
{
    if (ncmds < MAXCMD) { cmds[ncmds].name = name; cmds[ncmds].fn = fn; ncmds++; }
    else ESP_LOGW("console", "no room for the command %s (MAXCMD %d)", name, MAXCMD);
}
void console_secret(const char *key)
{
    if (nsecrets < 8) secrets[nsecrets++] = key;
    char v[100];                                          // its value now redacted in the log ring, before anyone logs it
    if (settings_get(key, v, sizeof v)) logring_secret_value(v);
    memset(v, 0, sizeof v);
}
int console_secret_count(void) { return nsecrets; }
const char *console_secret_at(int i) { return i >= 0 && i < nsecrets ? secrets[i] : NULL; }

static void handle(char *line)
{
    char *cmd = strtok(line, " "), *a = strtok(NULL, " "), *b = strtok(NULL, "");
    if (!cmd) return;
    if (!strcmp(cmd, "shot")) { if (a && !strcmp(a, "panel")) gfx_want_panel = true; else console_want_shot = true; printf("@OK shot\n"); }
    else if (!strcmp(cmd, "rows") && a && b) { console_want_rows[0] = atoi(a); console_want_rows[1] = atoi(b); }
    else if (!strcmp(cmd, "set") && a) {
        char *sl = strchr(a, '/');                       // APP/KEY: that app's setting
        bool ok;
        if (sl) { char ns[16]; *sl = 0; fig__settings_ns(a, ns); ok = settings_set_in(ns, sl + 1, b ? b : ""); *sl = '/'; }
        else ok = settings_set(a, b ? b : "");
        printf(ok ? "@OK set %s\n" : "@ERR set %s\n", a);
    } else if (!strcmp(cmd, "get") && a) {
        char v[160];
        bool secret = false;
        for (int i = 0; i < nsecrets; i++) if (!strcmp(a, secrets[i])) secret = true;
        if (settings_get(a, v, sizeof v)) printf("@OK %s %s\n", a, secret ? "(set)" : v);
        else printf("@OK %s (not set)\n", a);
    } else if (!strcmp(cmd, "tone")) console_want_tone = true;
    else if (!strcmp(cmd, "bench")) shapes_bench();
    else if (!strcmp(cmd, "version")) {
        const esp_app_desc_t *d = esp_app_get_description();
        char elf[17];
        esp_app_get_elf_sha256(elf, sizeof elf);
        printf("@OK version {\"version\": \"" FIG_OS_VERSION "\", \"commit\": \"%s\", \"idf\": \"%s\", \"elf\": \"%s\"}\n", fig_os_commit(), d->idf_ver, elf);
    }
    else if (!strcmp(cmd, "reboot")) { printf("@OK reboot\n"); fflush(stdout); vTaskDelay(pdMS_TO_TICKS(100)); esp_restart(); }
    else {
        int i;
        for (i = 0; i < ncmds; i++) if (!strcmp(cmd, cmds[i].name)) { cmds[i].fn(a, b); break; }
        if (i == ncmds) printf("@ERR unknown %s\n", cmd);
    }
    fflush(stdout);
}

// The console stays IDF's own (no USB driver): with the driver installed, logging from both cores at once froze
// every task that logged. Input is read straight from the USB serial's receive FIFO, polled, so nothing about the
// console's own settings changes (making stdin non-blocking did, and boot went wrong).
static void task(void *arg)
{
    // the line in PSRAM (internal RAM is the scarce kind)
    static char fallback[160];
    char *line = heap_caps_malloc(512, MALLOC_CAP_SPIRAM);
    int capn = 512;
    if (!line) { line = fallback; capn = sizeof fallback; }
    const int cap = capn;
    int n = 0;
    for (;;) {
        uint8_t buf[64];
        int got = usb_serial_jtag_ll_rxfifo_data_available() ? usb_serial_jtag_ll_read_rxfifo(buf, sizeof buf) : 0;
        // every 20 ms while the chip is held awake (pm.h) or a computer is on the USB port (then it never light-sleeps:
        // CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION); otherwise nothing can arrive, and once a second keeps the CPU asleep
        improv_poll();                   // (Improv Wi-Fi: a join's outcome; improv.c)
        if (!got) { vTaskDelay(pdMS_TO_TICKS(pm_awake() || usb_serial_jtag_is_connected() || improv_busy() ? 20 : 1000)); continue; }
        for (int i = 0; i < got; i++) {
            const uint8_t *rp = &buf[i];
            int k = improv_feed(buf[i], &rp);    // Improv's packets never reach the line
            if (k < 0) continue;
            for (int j = 0; j < (k ? k : 1); j++) {
                char c = rp[j];
                if (c == '\r') continue;
                if (c == '\n') { line[n] = 0; handle(line); n = 0; console_poked = true; pm_kick(); continue; }   // (the frame loop: a request for it)
                if (n < cap - 1) line[n++] = c;
            }
        }
    }
}

void console_start(void)
{
    ESP_LOGI("figos", "figOS " FIG_OS_VERSION " (%s)", fig_os_commit());    // (into the log ring: diagnostics have it)
    xTaskCreate(task, "console", 6144, NULL, 3, NULL);
}
