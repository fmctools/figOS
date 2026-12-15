# figOS on the Elecrow CrowPanel 1.28" rotary display

Status: runs on the board and in the 240 simulator. It answers design/os/multi-size.md's phases 2
(the board layer), 3 (missing parts), 4 (the knob) and 9 (the board), and takes a position on each of its decisions D2,
D3, D9–D13 and D15; D1 (density) and D4–D8 (re-laying the screens in dp) stay open, the screens still drawing through
the 466 reference transform.

## The board (checked on it)

From Elecrow's factory sketch and schematic (V1.0), each confirmed by the board running figOS:

| Part | Pins and setup | On the board |
| --- | --- | --- |
| Power | GPIO1 high: the LCD-3.3 rail (panel, backlight, the touch chip's I2C pull-ups), before anything; GPIO2 (5 V to the headers) left low; GPIO40 the green PWR LED (low lights it: off) | boots, panel and touch answer |
| Panel | GC9A01 240 × 240 IPS, SPI2: SCLK 10, MOSI 11, DC 3, CS 9, RST 14; BGR, colours inverted, mirrored left to right (MADCTL MX: with Elecrow's 0x08 the glass showed text backwards; setting `lcd.mx` 0 undoes it); backlight GPIO46, LEDC PWM 20 kHz, gamma 2.2 | 80 MHz stable: 10.7 ms a full frame, 284 ns/px with conversion; ~50 loops a second, 39 drawn |
| Touch | CST816D at 0x15 on I2C SDA 6 / SCL 7, INT 5, RST 13; INT pulsed, reset, 300 ms, auto-sleep off (0xFE = 0xFF) | chip id 0xB6; mapping checked by finger (2026-11-08: taps land on what they touch, a swipe in from the left edge goes back; settings `tp.mx`, `tp.my` mirror it without a reflash) |
| Knob | quadrature A 45 / B 42 (external 10 k pull-ups), PCNT ×4 with a 1 µs glitch filter, 4 edges a detent (as Elecrow's sketch; 2, read off the part number, made every click two steps), learnt from where the knob rests (12 rests; 2 only when it rests at both places about as often) and kept; its press GPIO41 (low); settings `knob.cpd` and `knob.dir` | 4 edges a detent and the direction checked by hand (2026-11-08; `knob` prints the raw count) |
| LEDs | five WS2812 (RGB4020 side-emitting) on GPIO48 via a level shifter, GRB, always powered | `leds` reads back what was sent |
| Absent | no IMU, speaker, mics, battery chip, RTC | the schematic; `fig_has` says so |

Flash 16 MB (layout 2-16: `partitions-16mb.csv`), octal PSRAM 8 MB. Before the first figOS flash,
`bin/figos-board flash` stops and prints the command that copies the factory firmware:
`esptool.py --chip esp32s3 -p PORT read_flash 0 ALL backup.bin`. It writes the whole 16 MB flash to `backup.bin` in
the current folder, and `esptool.py --chip esp32s3 -p PORT write_flash 0 backup.bin` restores it.

Build and flash: `bin/figos-board flash` (macOS, Linux, Windows) reads the chip's flash size (16 MB: the CrowPanel; 32 MB:
the 1.75C), builds for that board in its own folder (`build-crowpanel`) and flashes it; `--board crowpanel-1.28` names
it, and another board's firmware is refused before anything is written. By hand: `FIGOS_BOARD=crowpanel-1.28 idf.py -B
build-crowpanel build`, then `idf.py -B build-crowpanel -p PORT flash`. The board tools take the port: `FIGOS_PORT=PORT
bin/figos-board …` (two boards on one computer: one serial reader each, per port). The reader sends the computer's time
and time zone on connect, on reconnect and at each boot (`clock EPOCH TZ`, the zone kept as the setting `tz`): a desk
board with no Wi-Fi yet still shows the local time.

## The decisions

- **D2, the input map.** The knob's press is home, as Wear's crown (on the face: the launcher; on the launcher: the face;
  in an app: the face). Apps get the knob's turn and hold, not its press. A 0.8 s hold no app takes: the power menu.
  BOOT (on the back) is the bottom button. Quick settings' Mute tile is Lock, and the power menu's Turn off is Lock
  (no power switch: it runs while it has 5 V).
- **D3, a turn where there's no list.** The launcher: a focus ring moving app to app, its name under it, the press opens
  it (a knob-only path: press, turn, press). The face: Galaxy Watch's bezel (clockwise tiles one a detent,
  anticlockwise the notifications and through their cards, back to the face from the top). Quick settings: brightness.
  Dialogs: taken, nothing happens.
- **D9, alarms with no speaker.** Every `FIG_SFX_ALARM` (Timer, Pomodoro, the Alarm ring again until the user acts) pulses
  every light in the app's colour for 1.6 s, so the lights ring as long as the sound would; also with the screen off.
- **D10, apps that need a missing part.** Left out (`fig_app_t.needs`): Level and Tilt Maze (the IMU), Notes (the mic).
- **D11, the power menu.** Change face, Restart, Lock.
- **D13, the LEDs: one story** (sys/leds.c; the first version flashed brighter with each detent in mixed colours, which
  read as meaningless). They're the screen's edge: their brightness follows the screen's (and its dim), off when
  nothing happens, the screen on or off (2026-11-10: quiet means off); with the screen off only an alarm, one still,
  very dim light at 6 o'clock for notifications that came while it was off, and a lamp the user turned on. One colour: what you're looking at (the app's icon colour, worked out from its artwork; a warm white for
  the system's screens) or what you're choosing (the launcher's app in focus, Lamp's hue: `fig_rotary_colour`). The knob
  shows where you are, not that you moved: a steady dot at your place (a list, the home's page, the launcher's focus) or
  a fill for a value (a slider, brightness), gone 1.5 s after; a finger changing a toolkit control or scrolling a list
  gives the same light (design/os/leds.md section 8, one row per component). Events are one soft pulse; an alarm pulses
  until you act.
  Games say where you are too: 2048's row fills toward 2048 with the biggest tile, a new biggest tile is one pulse.
  Settings › Lights: Off, Low, Medium, High.
  **A ring, not a row** (2026-11-09…10, design/os/leds.md): the five sit round the edge, 72° apart (light 0 at 108°,
  then anticlockwise: 108, 36, 324, 252, 180; measured with a test app, LED Test, since removed: Lamp's ring is that test now), `fig_leds_angle`. Whatever moves on them is
  composed in physical light and encoded once (the OS sends v^2.2: a crossfade of values dipped between two lights):
  `fig_leds_point`, `fig_leds_arc`, `fig_leds_glide` for apps; the OS's knob light is a point on a gauge from 8 o'clock
  over the top to 4 o'clock (each end one light alone, light 4 at 6 o'clock the gap), a value fills that gauge, a turn
  with no place moves a light one light round per detent the way the knob turned; the notification glow sits at 6
  o'clock. An app that sets its lights owns them (no knob light or lamp over Orbit's paddle). The driver keeps the whole
  frame in the RMT's memory (144 symbols: a refill delayed by Wi-Fi sent wrong bits).
- **D15, text editing with no mic.** Notes is left out (`.needs = FIG_HW_MIC`, 2026-11-08: Notes doesn't make
  sense on this device; a quick note by voice is what it is for, and a 240 px glass is no place to edit text).
- **Type at 240.** The three smallest roles one step larger on a small panel (Body Small 26 px, Body Extra Small 24 px,
  Label Small 27 px in the reference space: none under 12 panel px), generated by tools/fonts/build-fonts.py.

- **Acceleration.** One step a click when turned slowly; from 8 clicks a second each click moves more, up to 5
  steps (a 6-click flick in 0.2 s moves 18 hues in Lamp); a 0.25 s pause or a change of direction starts again at one.
  Setting `knob.accel` (0 off, 1, 2).

## Made for this device: Lamp

`apps/lamp` (needs the LEDs): the knob turns round a ring of 24 hues and three whites on the rim, its hold goes to
Brightness and to Effect (Steady, Breathe, Candle, Rainbow, Comet), a tap in the middle turns it on and off. The OS
animates the effect on the LEDs (`fig_leds_lamp`), so the light stays with the screen off and under other apps. While
the colour ring turns (the knob in Colour, or a finger round the ring) Lamp owns the lights: an arc of the chosen colour
follows the marker round the five (`fig_leds_begin`, `fig_leds_arc`, half a light's spacing each side, gliding); 0.8 s
after the turn stops it lets go and all five show the lamp again. With the console's `leds`, that is how to test the
lights now (LED Test was removed, 2026-11-10).

## Made for this device: Orbit

`apps/orbit`: a game for the knob and a tap. A ball flies inside the glass; the knob turns a paddle round the rim
(15° a slow click; a fast turn accelerates with half the OS's extra, at most 45° a click); a tap slows time for
1.5 s (it charges again over 8 s); a gem the ball flies through is worth 5; at 15 points a second ball joins. The start screen plays itself. The LEDs show the paddle
where it is (an arc of light round the ring: `fig_leds_arc`, design/os/leds.md), pulse for a gem and flash red for a lost ball. On a board without a knob, a finger dragged round the rim steers.

## Still to do

- By hand on the board: BOOT's reach with the case on, light-sleep wakes from the knob.
- The screens in dp at 192 dp (multi-size.md D1, D4–D8): today they're the 466 layouts at 0.515 with the type floor.
- Goldens at 240 (phase 7).
