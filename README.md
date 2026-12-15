# figOS

figOS is a small-screen operating system for round ESP32-S3 boards. It has a watch face, an app launcher, quick
settings, Settings, notifications, dialogs and a toolkit of Wear OS-style components, with spring-based motion and the
Wear type scale.

Apps come two ways:

- **C apps**, compiled into the firmware, written against one header, `components/figos/include/figos.h`.
- **WebAssembly apps**, installed from a computer over USB without reflashing. Each one runs in a sandbox: a fault
  in the app (a write outside its memory, a bad pointer, a loop that never returns) closes that app with a
  notification, and the device keeps running.

A simulator runs the whole OS on macOS or Windows (on Linux it builds, but is mostly untested), in a window or headless, and writes PNGs,
films and GIFs of every screen, with a cost model that estimates each frame's time on the board.

![A photo of a round device held in two hands, with figOS's 2048 app added to its screen in an image edit](docs/images/figos-hand.webp)

**Status: v0.1, a developer preview.** The firmware runs on the two boards below. Installable WebAssembly apps are
built into both firmwares and have been installed and run on the Waveshare board. Not in v0.1: updates over the air (updates go over the USB cable), Bluetooth, and notifications from a
phone. The C API is experimental and can change in any 0.x release. See [docs/known-issues.md](docs/known-issues.md).

## Supported boards

| Board | Screen | Input | Also on the board |
| --- | --- | --- | --- |
| [Waveshare ESP32-S3-Touch-AMOLED-1.75C](https://www.waveshare.com/esp32-s3-touch-amoled-1.75c.htm), the 32 MB flash variant | 1.75" round AMOLED, 466 × 466, touch | touch, two buttons | motion sensor (QMI8658), speaker, two microphones, battery gauge (AXP2101) |
| [Elecrow CrowPanel 1.28" HMI ESP32 Rotary Display](https://www.elecrow.com/crowpanel-1-28inch-hmi-esp32-rotary-display-240-240-ips-round-touch-knob-screen.html) | 1.28" round IPS, 240 × 240, touch | touch, a rotary knob that is also its button | five LEDs round the edge |

Both use an ESP32-S3 with 8 MB of PSRAM. Neither has a real-time clock or a vibration motor. The facts for each board
are in `tools/figos/profiles/`.

## Quick start

Run the simulator first. It needs no board and no ESP-IDF.

```bash
git clone https://github.com/lcoutodemos/figOS figos && cd figos
bin/figos doctor              # checks the tools and prints the command for anything missing
bin/figos sim                 # the whole firmware in a window: the mouse is the finger, Up/Down the buttons
bin/figos sim timer tour      # or a scripted run, headless: shots, a contact sheet, a GIF, the frame budgets
```

Then a board (ESP-IDF 5.5.2, which `bin/figos doctor --board` checks):

```bash
bin/figos-board flash         # builds for the board on USB (told apart by its flash size) and flashes it
bin/figos-board wifi          # joins a Wi-Fi network over the same cable
```

On Windows, run the same commands as `bin\figos …` and `bin\figos-board …`.

## Documentation

- [Getting started](docs/getting-started.md): prerequisites on macOS, Linux and Windows, the simulator, flashing each
  board, Wi-Fi, the time.
- [Tutorial](docs/tutorial.md): a first C app, checked, run in the simulator and on the CrowPanel; then a WebAssembly
  app installed without reflashing.
- [Writing apps](docs/apps.md): where the API is, the rules `figos check` enforces, the LED API.
- [Components](docs/components.md) and [Patterns](docs/patterns.md): what each component is for, and the rules for putting an app together.
- [Recovery](docs/recovery.md): safe mode, crash quarantine, recovering and reflashing over USB, erasing settings.
- [Known issues](docs/known-issues.md): hardware limits, what is not verified yet, what is not built yet.
- [AGENTS.md](AGENTS.md): the full app API, the toolkit, the rules and the scenario language, for coding agents and
  people.
- [CONTRIBUTING.md](CONTRIBUTING.md) and [SECURITY.md](SECURITY.md).

## What's here

```
components/figos/   the OS: core/ (board, drawing, text, theme, audio, settings, Wi-Fi, console), ui/ (the toolkit),
                    sys/ (the system UI), include/ (the app API: figos.h)
apps/               the reference apps: timer, pomodoro, tiles (2048), level, tiltmaze, weather, controller, notes,
                    playground (Sample UI), lamp (CrowPanel only), orbit
main/               boots figOS with the reference apps
wasm-apps/          installable WebAssembly apps: tally (an example), crash (a deliberately faulty app for tests)
bin/figos           the app tools: doctor, new app, sim, check, install, an MCP server, the web flasher
bin/figos-board     the board over USB: flash, Wi-Fi, settings, screenshots, logs, recovery
tools/host/         the simulator and test harness: the firmware compiled for the computer, scenarios, goldens
tools/wasm/         the WebAssembly app header (figos_app.h) and build script
tools/figos/        the app template and the board profiles
web/                the web flasher (Chrome or Edge; not yet tested against a board)
link/               figOS Link: the device-to-computer protocol (SPEC.md), host libraries, example hosts
```

## Versioning

| What | Now | The promise |
| --- | --- | --- |
| Firmware | 0.1.0 (`components/figos/core/fig_version.h`) | Semantic versioning. In 0.x any release can change behaviour; the release notes say how. An update keeps settings and data unless its notes say otherwise. |
| C SDK | experimental (`FIG_API_MAJOR`, `FIG_API_MINOR` in `figos.h`) | Source compatibility only, and only within a release. Apps are compiled into the firmware; there is no binary interface. |
| WebAssembly app ABI | 1 (`FIG_ABI` in `tools/wasm/figos_app.h`) | The ABI is written into each app's manifest. An install is refused when the module's ABI is not the firmware's. |
| Link wire protocol | 1.0 (`link/SPEC.md`) | Within 1.x, any device and any host work together. |
| Host libraries | 0.1.0 (`link/js`, `link/py`) | Used from this repository, not published. Their API can change in 0.x. |

## Licence and credits

figOS is under the Apache License 2.0 (`LICENSE`). The third-party work in it is listed in `NOTICE`, and the names
figOS uses, its own among them, in `TRADEMARKS.md`.

figOS is not affiliated with, endorsed by or sponsored by Google. Wear OS, Material, Google Sans and Google Sans Flex
are trademarks of Google LLC; they are named here only to describe what figOS is modelled on.

- Google Sans Flex, by Google, under the SIL Open Font License 1.1 (`components/figos/assets/fonts/OFL.txt`,
  `components/figos/assets/fonts/TRADEMARKS.md`). The OS embeds static instances made from it by `tools/fonts/build-fonts.py`.
- Material Symbols icons, by Google, under the Apache License 2.0, taken from Google's Wear OS Material 3 design kit
  and (the weather set and the first wave's icons) from google/material-design-icons, Material Symbols Rounded
  (`components/figos/include/fig_icons.h`, generated from Material Symbols by the maintainers' icon generator; `components/figos/ui/APACHE-2.0.txt`).
- Jetpack Compose and Android, by The Android Open Source Project, under the Apache License 2.0: the springs, the fling
  decay and the velocity tracker in `components/figos/ui/spring.c` follow their algorithms and constants.
- Monocypher, by Loup Vaillant and contributors, under the 2-clause BSD licence or CC0 1.0
  (`components/figos/third_party/monocypher/`): figOS Link's X25519 and ChaCha20-Poly1305.
- Mona Sans and Monaspace Neon, by GitHub, under the SIL Open Font License 1.1 (`components/figos/assets/`, with
  `MonaSans-OFL.txt` and `MonaspaceNeon-OFL.txt`).
- stb_truetype, by Sean Barrett, public domain or MIT (`components/figos/third_party/stb_truetype.h`).
- WAMR (WebAssembly Micro Runtime) 2.4.5, by the Bytecode Alliance and contributors, under the Apache License 2.0
  with LLVM Exceptions (`components/wamr/`): the runtime for installed apps.
- ESP-IDF, by Espressif, and the Waveshare board support package, under the Apache License 2.0 (fetched by the ESP-IDF
  component manager, not included).
- cJSON, by Dave Gamble and contributors, under the MIT License: the board gets it from the ESP-IDF component manager
  (`espressif/cjson`); the host harness carries a copy (`tools/host/third_party/cJSON`, with its LICENSE).
- 2048 (`apps/tiles`): the game and its rules are Gabriele Cirulli's 2048 (github.com/gabrielecirulli/2048, MIT
  License), written again in C for figOS; no code or artwork is copied.
- Weather data (`apps/weather`): Open-Meteo (open-meteo.com), under CC BY 4.0, credited in the app's About. Open-Meteo's
  free API is for non-commercial use (fewer than 10,000 calls a day): a commercial product built on figOS needs its
  commercial plan or another provider. The app calls it every 30 minutes, with no key.
- Date arithmetic in `apps/weather` (days from a civil date): Howard Hinnant's public-domain algorithm.
