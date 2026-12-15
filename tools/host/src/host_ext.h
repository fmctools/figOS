// An app's own part of the host harness: scenario words, a contact sheet, a tag on each frame's hash and a report
// after a run, for what only that app knows (a product's own server state, its own art). An extension is a C file the
// app's host.mk adds to the build (see README.md, "Apps with their own host part"); it registers itself:
//
//   static bool cmd(const char *cmd, const char *args, const char *line) { if (!strcmp(cmd, "mood")) { …; return true; } return false; }
//   static const host_ext_t EXT = { .name = "myapp", .command = cmd };
//   HOST_EXT(EXT)
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct host_ext {
    const char *name;
    /// A scenario (or simulator) line the harness doesn't read itself: true when taken. cmd is its first word, args
    /// the rest; host_bad(line) for one it can't read.
    bool (*command)(const char *cmd, const char *args, const char *line);
    /// A word written after each frame's CRC in --hashes files (the app's state, to read a damage diff by).
    const char *(*tag)(void);
    /// After a run's summary line: what the app's stand-ins got (printed).
    void (*report)(void);
    /// The simulator's scroll wheel.
    void (*wheel)(float d);
    /// figos-host sheet --out PATH: start the firmware (host_start_main), drive it, write PATH; 0 when written.
    int (*sheet)(const char *path);
} host_ext_t;

void host_ext_register(const host_ext_t *e);
#define HOST_EXT(var) static void __attribute__((constructor)) var##_register(void) { host_ext_register(&var); }

// the harness's side (host_ext.c dispatches to every registered extension)
bool host_ext_command(const char *cmd, const char *args, const char *line);
const char *host_ext_tag(void);
void host_ext_report(void);
void host_ext_wheel(float d);
int host_ext_sheet(const char *path);          // < 0: no extension makes one

// what an extension can call (host.c)
void host_bad(const char *line);               // an unreadable line: exits a scenario run, an error reply in the simulator
void host_wait(double s);                      // let the firmware run S seconds of the fake clock
void host_run_line(const char *line);          // one scenario line
const char *host_rest_of(const char *line, int skip);   // line past its first `skip` words
int host_line_no(void);                        // the scenario's line number
const char *host_scenario_path(void);          // the scenario file being run (NULL: none)
int host_frame_no(void);                       // frames drawn so far
void host_start_main(void);                    // app_main as the "main" task (a sheet starts the firmware itself)
/// Text on an RGB888 image (W × H), top-left at (x, y), px high, in col (0xRRGGBB): for sheets.
void host_sheet_text(uint8_t *img, int W, int H, float x, float y, float px, const char *s, uint32_t col);
