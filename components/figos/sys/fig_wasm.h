// (the OS's own) installed apps: WebAssembly modules in a sandbox (sys/wasm_apps.c, design/os/installable-apps.md)
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

struct fig_app;

#define FIG_WASM_MAX 32                    // installed apps, at most (each a slot: its trampolines, ~0.5 KB of PSRAM)
#define FIG_WASM_ID_MAX 15                 // an installed app's id (its store keys hold it: "c.ID.GEN.NNN" ≤ 31 bytes)
#define FIG_WASM_SIZE_MAX (256 * 1024)     // a module, at most
/// Apps in the OS's list, built-in and installed (os.c MAXAPPS): 16 built in and 32 installed. Each costs
/// the OS 17 bytes of internal RAM (os.c's per-app arrays) and, installed, its slot in PSRAM; an installed app's runtime
/// (~85 KB, PSRAM) exists only while it runs.
#define FIG_APPS_MAX (16 + FIG_WASM_MAX)

/// At boot, after the store opens and before the apps' on_start: the installed apps registered, stale chunks swept.
void fig__wasm_boot(void);
/// Each frame: the console's requests (install, remove, list), on the frame loop.
void fig__wasm_frame(void);
/// Installs (or updates) a module; on the frame loop. version: the store's build number, kept with it and shown by
/// `app list` (0: none). NULL, or why not (a sentence for the person installing).
const char *fig__wasm_install(const uint8_t *bytes, uint32_t size, uint32_t version, char *id_out, int id_cap);
/// A module for the frame loop to install as the console's `app end` does (its "@APP …" line says how it went): bytes
/// from heap_caps_malloc, the OS's from then on. false (the bytes still the caller's): a request is under way, try later
bool fig__wasm_take(uint8_t *bytes, uint32_t size, uint32_t version);
const char *fig__wasm_uninstall(const char *id);
int fig__wasm_count(void);
/// a is an installed app's.
bool fig__wasm_is(const struct fig_app *a);
/// The memory a loaded installed app holds (about: module, its memory, stack), else 0.
size_t fig__wasm_bytes(const struct fig_app *a);
/// Unloads it (not while its screen is on the stack, nor the face app's).
void fig__wasm_close(const struct fig_app *a);
bool fig__wasm_saved(const struct fig_app *a);      // unloaded, its place kept
/// An installed app's face loaded, memory given back for it if need be (never inside a draw); chosen: the user picked it, so
/// one that broke or found no memory gets another try. false: it can't run now. (Not an installed app's: true.)
bool fig__wasm_face_load(const struct fig_app *a, bool chosen);
/// Its memory back, unless the app is in use (the face, a screen, background work).
void fig__wasm_face_rest(const struct fig_app *a);
/// A reply from the phone's services (R1A…; the board, on the frame loop's thread): kept for the app that asked.
void fig__wasm_phone(const void *msg, int n);
/// The console's `app …` (fig_console_fn).
void fig__wasm_console(const char *a, const char *rest);
/// (os.c) An app leaves the list (an installed app removed): its screens must be gone already.
void fig__app_unregister(const struct fig_app *app);
const struct fig_app *fig__app_any(const char *id);
