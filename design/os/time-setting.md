# The time without Wi-Fi

The Waveshare 1.75C and the CrowPanel have no RTC (tools/figos/profiles: `"rtc": present false`). After a power loss the
clock starts at 1970, so the OS has to say that the time is not set and how to set it.
This note is the design; the code is `components/figos/sys/clock.c` (the time's state, zones, formats) and
`sys/datetime_ui.c` (the screens). The golden tour is `tools/host/scenarios/p10-time.scn`.

## Where the time comes from, and how sure it is

| Source | How | Kept through a restart | Kept through a power loss | What the UI says |
| --- | --- | --- | --- | --- |
| Not set | 1970 after power-on | | | "Time not set" |
| Wi-Fi (SNTP) | `esp_sntp`, every hour once Wi-Fi is up; wins over every other source | yes | no | "From the internet over Wi-Fi, checked every hour." |
| Computer | `clock EPOCH POSIX [IANA]` from `figos-board serial` on USB | yes | no | "From the computer on USB. Wi-Fi replaces it when it connects." |
| By hand | Settings › Date & time | yes | no | "Set by hand at 7:12 PM. It can drift; Wi-Fi replaces it when it connects." |

Every known state ends with one sentence about power: "A restart keeps it; a power loss clears it." After a restart
the card starts with "Kept through a restart.", keeps the source's line and ends "A power loss clears it."

**How a restart keeps it.** ESP-IDF's system time (`CONFIG_LIBC_TIME_SYSCALL_USE_RTC_HRT`) keeps counting through a
software reset (the RTC timer and the boot time live in the RTC domain); a power loss or the EN pin clears it. The
source and when it was set go in `RTC_NOINIT_ATTR` memory with a magic and a checksum, so the OS can say where a kept
time came from. A time with no valid record after a restart is still shown, as "Kept through a restart." alone.

**Drift.** While running the clock is the crystal's (tens of ppm: about a second a day). With the screen off and light
sleep on (the `pm` builds) the RTC timer runs on the internal RC oscillator, which drifts more. The copy says "can drift"
and gives no number until the board measures one (board check below).

**The last known time.** The setting `clock.last` keeps the wall time (written when the time is set and once an hour).
After a power loss the pickers open on it, so setting the time is a few detents, not a scroll from 2024.

## The states on screen

**TimeText**, not set: "Time not set" in the same arc and style (onSurfaceVariant instead of the time's colour, so it
reads as a state, not a time). Beside a top bar's button (Pomodoro), where the room is short: `--:--`.

**The faces**, not set: the digits become dashes in the face's dim ink (the roll still works when the time arrives),
and the date's place says "Time not set" in tertiary (the "needs you" role), in that face's date style:

| Face | Digits | Where the words go |
| --- | --- | --- |
| Modular | `--:--` dim | the date row above the time |
| Bold | `--` over `--` dim | the middle row, upper case as its date ("TIME NOT SET") |
| Companion | `--:--` dim | the date row |
| Card | `--:--` dim, on the card | the card's date row |

A tap anywhere on the face that isn't a slot, the hero or the ongoing chip opens Settings › Date & time while the time
is not set. Complications are unchanged.

## Settings › Date & time

A row at the end of Settings, after System (the rows above keep their places): "Date & time", icon `schedule`, its line "7:30 PM · Wi-Fi", "7:30 PM · By hand",
"7:30 PM · Computer", or "Not set".

The screen is a list (the OS's other Settings screens' look), TimeText on top:

1. Header "Date & time".
2. A card of facts (About's card): the time large ("7:30 PM" / "Not set"), the date under it, then the source's
   sentence and the power sentence (above). Not set: "This device has no clock battery, so a power loss clears the
   time. Wi-Fi sets it again, or set it below."
3. "Time" (its value, or "Not set") → the time picker.
4. "Date" ("Sun 9 Nov 2026", or "Not set") → the date picker.
5. "Time zone" ("Los Angeles · UTC−8", or "UTC · none chosen") → the regions.
6. "24-hour clock" (a switch row).

## The pickers (after Wear OS M3's TimePicker and DatePicker)

Wear M3's pickers: columns of values, the chosen row in a box, the column's name above, a confirm button at the bottom.
figOS already has that shape: the twin wheels (`fig_wheels_t`, Timer's Alarm page). The pickers use them in
the system's colours, the EdgeButton below (its label "Set", or "Next"), and the top bar's capsule for the third
column, as figOS does for a choice ("one blind button, its label the current choice"). No TimeText on a picker: the
screen is setting it.

The twin wheels now fit a long row to 100 px, not 112, so a month keeps clear of the box's outline; digits are narrower
than that, so Timer's Alarm and the Sample UI draw as before (their goldens unchanged).

**Time.** Hours left, minutes right (the next value below, as Wear's). 24-hour: hours 00–23, the title "Time" above.
12-hour: hours 1–12, and the capsule says "AM" or "PM"; its blind has the two rows. The EdgeButton "Set" sets the time
with :00 seconds and the date as it is. When the date isn't known either, the button says "Next" and goes on to the
date picker, whose "Set" sets both and goes back to Date & time.

**Date.** Day left (1–31), month right (JAN–DEC: upper case, as the Bold face's days, so no descender (Sep, Aug)
reaches into the box), the capsule the year ("2026"; its blind 2024–2040). A day past the
month's end turns back to its last day when the month changes. "Set" keeps the time of day.

**Time zone.** Regions (UTC, Americas, Europe, Africa & Middle East, Asia, Australia & Pacific; the chosen zone's region
shows it), then a region's zones as radio rows: the city, and under it its standard offset and whether it has daylight saving
("UTC−8 · daylight saving"). A pick shows its check for 250 ms, then goes back to Date & time. The zone is kept as its IANA name (`tz.id`) with its POSIX rule (`tz`).

**A zone changed after the time was set by hand** keeps the wall clock the user set (it was read off a clock in the
zone they meant); a time from Wi-Fi or a computer is an instant, so the wall clock moves with the zone.

**No Pacific default.** With no zone chosen the time is UTC and the row says so. A board with `tz` from a computer
(before this change) keeps it, shown by name when the rule matches a zone in the table.

## The zones: offline, built in

70 zones, each an IANA name and the POSIX rule from tzdata's footer (2026), so daylight saving needs no network.
Names in angle brackets (`<-03>3`) are written as letters (`STD3`), in case newlib's parser lacks the quoted form; the
names are never shown. `figos-host sys-test` checks every zone against the computer's tz database, hour by hour, from
November 2026 to 2028 (Vancouver and Edmonton moved to all-year summer time in March 2026: one rule since). A table is
a snapshot: a country that changes its rules needs a firmware with a new table.

- **UTC**
- **Americas** (19): Honolulu, Anchorage, Los Angeles, Vancouver, Phoenix, Denver, Edmonton, Chicago, Mexico City,
  New York, Toronto, Halifax, St. John's, Bogotá, Lima, Caracas, Santiago, São Paulo, Buenos Aires
- **Europe** (18): Reykjavík, London, Dublin, Lisbon, Madrid, Paris, Brussels, Amsterdam, Berlin, Zurich, Rome,
  Stockholm, Warsaw, Athens, Helsinki, Kyiv, Istanbul, Moscow
- **Africa & Middle East** (8): Lagos, Cairo, Johannesburg, Nairobi, Jerusalem, Riyadh, Dubai, Tehran
- **Asia** (15): Karachi, Kolkata, Kathmandu, Dhaka, Bangkok, Jakarta, Ho Chi Minh City, Singapore, Kuala Lumpur,
  Hong Kong, Shanghai, Taipei, Manila, Seoul, Tokyo
- **Australia & Pacific** (9): Perth, Darwin, Adelaide, Brisbane, Sydney, Melbourne, Hobart, Auckland, Fiji

Left out: Casablanca (Morocco's Ramadan change has no POSIX rule) and zones whose rules change by decree each year.

## 12/24 h

Setting `clock.24` (default 12-hour, as before). It sets TimeText, the faces, the notifications' times and the pickers.
24-hour writes `07:30`, as Timer's Alarm does; 12-hour `7:30`.

## Scenario and console words

`time` (the state), `time unset` (the clock back to 1970, as after a power loss), `time set YYYY-MM-DD HH:MM` (by
hand), `time 24h on|off`, `time zone IANA`; host only: `time sync [EPOCH]` (as SNTP), `time kept` (as after a restart).
In a scenario: `console time …`.

## Board checks (2026-11-09, the Waveshare 1.75C)

The serial reader sends the computer's time when it connects and at each boot (`clock`, the source "computer"), so a
board on USB never shows "Time not set" for long; `FIGOS_SEND_CLOCK=0 bin/figos-board serial` starts a reader that
doesn't, to see the board's own time.

- **A power loss: not done by command.** A reset from the Mac (esptool's RTS, the reset reason "the USB port") is a
  restart, not a power loss: the time was kept ("wifi (kept through a restart)" at 2.5 s, before Wi-Fi joined). A real
  unplug of the battery and USB is still to do by hand. The state was made with `time unset` (1970, as after a power
  loss) instead: `time` says "not set"; the Modular face shows "Time not set" in tertiary over dim dashes; a tap on the
  digits opened Date & time ("Not set", the no-clock-battery sentence, TimeText's "Time not set"). Pass.
- **By hand, then `reboot`:** set to 9:41 AM (the real time was 3:22); the card said "Set by hand at 9:41 AM. It can
  drift; Wi-Fi replaces it when it connects. A restart keeps it; a power loss clears it." After `reboot`, `time` said
  "9:41 AM · hand (kept through a restart)" three times before Wi-Fi joined at 6.5 s. Pass. (The card after the restart wasn't shot:
  Wi-Fi replaces the time about 3 s after the screen is up, before Settings can be reached.)
- **Wi-Fi up, SNTP takes over:** Wi-Fi joined at 6.5 s after the restart and the next `time`, about a second later, said
  "3:22 AM · wifi". Pass. (For one reading in between the time was already SNTP's and the source still "hand
  (kept…)": the two are set by different tasks.)
- **Zones** (`time zone IANA`, then `time`, against the Mac's `TZ=… date` the same minute): Los Angeles 3:23 AM (PST),
  Sydney 10:23 PM (AEDT, daylight saving), Santiago 8:23 AM (−03, its summer rule), Kolkata 4:53 PM (+05:30). All four
  equal. The board's zone was put back as it was (`tz` PST8PDT,M3.2.0,M11.1.0, no `tz.id`).
- Still to do by hand: a real power loss (unplugged), drift over 24 h with the screen off.
