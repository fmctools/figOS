# The Controller host (figOS Link example)

A deck of actions on your Mac for the figOS app Controller (`apps/controller`): play/pause and the other media keys,
keystrokes, Shortcuts, shell commands, opening apps and URLs. The device sends an action's id; this program decides what
it does. It is the reference for a "Stream Deck for the device" host; another host serving `controller` works the same.

```bash
cd link/js && npm install                     # once: the library's crypto (@noble)
cd ../examples/controller
node controller.ts pair                       # the device: Settings › Connected devices › Pair; compare the codes,
                                              # switch Controller on, Allow; say y here twice (the code, then "control this Mac")
node controller.ts                            # serve, in the foreground (Ctrl-C stops it); nothing is installed to start at login
node controller.ts devices | enable ID | disable ID | forget ID
node controller.ts --config my-deck.json      # your own deck (deck.json is the example)
```

**As a Mac app (the way to run it day to day):** `node link/js/mac/make-app.ts link/examples/controller` builds
`~/Applications/Controller Host.app`: a menu-bar app with each device and its "Can control this Mac" switch (the
`enable`/`disable` commands' place), Pair, Forget, Start at Login, Open Accessibility Settings; Accessibility is asked
as "Controller Host" (link/README.md, "A Mac app in one command"). Same key and pairings as the terminal host.

Or double-click `run-controller.command` in Finder: it runs the host in a Terminal window, so macOS asks for
Accessibility in Terminal's name (switch on Terminal once; it stops when the window closes).

**On Windows** the same commands run (Node.js 23.6 or newer), with `deck-windows.json` as the deck and
`helper/figkeys.ps1` as its hands: keystrokes and media keys through SendInput (no permission to ask for; `cmd` in a
key means Ctrl, `win` the Windows key), the volume through Core Audio (the default output's; a change of default
output, such as headphones plugged in, moves it to the new one), a laptop's brightness through WMI, the app in
front by its program name (`msedge`, `chrome`, `spotify`: the keys of `apps`), the lock screen as "locked". Shell
actions run in `cmd.exe`, `open` uses `start`; Shortcuts and AppleScript actions are refused (macOS only). The key is
kept with DPAPI for your Windows account (`%APPDATA%\figos-link\<appId>`). Windows has no mDNS advertiser here, so
pair with the device's address: `node controller.ts pair IP:PORT` (Settings › Connected devices › Pair shows it). Or
double-click `run-controller.cmd`. Keystrokes can't reach a window running as administrator (Windows' rule).

## The deck (`deck.json`)

```json
{ "actions": [ { "id": "playpause", "label": "Play / pause", "icon": "playpause", "kind": "media", "key": "playpause" } ],
  "apps": { "com.apple.Safari": { "name": "Safari", "actions": [ { "id": "s.reload", "label": "Reload", "kind": "keys", "key": "cmd+r", "app": "com.apple.Safari" } ] } } }
```

| kind | does | needs |
| --- | --- | --- |
| `media` | `key`: playpause, next, previous, volup, voldown, mute | Accessibility |
| `keys` | `key`: a keystroke such as `cmd+shift+3`; with `app`, only while that app is in front | Accessibility |
| `shortcut` | `shortcuts run "<shortcut>"`; asks on the device first unless `"confirm": false` | the shortcut's own |
| `shell` | `/bin/sh -c "<command>"`; always asks on the device first | |
| `open` | `open <target>`: an app name or a URL | |
| `applescript` | `osascript -e "<script>"`; always asks first | Automation for the apps it drives |

`controls` are levels the device drags: `volume` (the Mac's output volume) and `brightness` (the built-in display's;
an external display isn't offered). The first two show side by side on Controller's sound page, and every one on its
dial. A level that can't be read here isn't offered.

`apps` adds actions while that app (bundle id) is in front on the Mac; the device shows them under its name and gets the
new deck when the front app changes. `icon` is one of: playpause, pause, stop, next, previous, volume_up, volume_down,
mute, keyboard, terminal, open, screenshot, lock, light, bolt, music, mic, timer, edit, laptop, refresh, settings, apps,
coffee, notifications.

## When the device may act

- A device is off until you turn it on here (the question after pairing, or `enable ID`). Forgetting it (here, or on
  the device) refuses it from then on.
- Nothing runs while the Mac is locked.
- `shell`, `applescript` and (by default) `shortcut` need the device's confirm: the device shows a dialog first.
- A press is a request with a 1-second deadline, never queued: a late one is dropped before it runs, and the device says
  "Didn't hear back from your Mac" when no answer came (the outcome is unknown; it doesn't retry).

## macOS permissions

Media keys and keystrokes are posted by a small helper (`helper/figkeys.swift`, compiled with `swiftc` on the first
run into `~/Library/Application Support/figos-link/dev.figos.example.controller/`). macOS lets a program post them only
when the app it runs in is turned on in **System Settings › Privacy & Security › Accessibility**. On the first start the
host asks macOS, which shows "“Terminal” would like to control this computer using accessibility features" (or the name
of the app you run it in): click **Open System Settings**, switch that app on, and start the host again. Until then the
device shows what to switch on. (`--no-ask` skips the question.) When the host lacks it, the device's
deck says which app to switch on ("Switch on Terminal in Privacy & Security › Accessibility") and offers **Open on
Mac**: the host opens System Settings at that pane (Automation's for AppleScript actions); once it's on, the deck
comes back without the card. A shared host should be a signed app with its own bundle id, so the switch names it
rather than your terminal (`link/README.md`).

## Checking it end to end

`helper/testplayer.swift` is a silent media player: it becomes the Mac's "Now Playing" app and prints the time each time
play/pause toggles it (or use Music). Build it into a small app bundle (a bare binary can't be Now Playing), run it, then
press Play / pause on the device, or send `controller press playpause` to the board's console (the simulator: `bin/figos
dev console controller press playpause`). The device logs `act playpause: done in N ms` (the round trip) and the host
`playpause in N ms`.

## Messages (Controller's own, version 1)

| | |
| --- | --- |
| device → host `REQ deck {}` | `{"enabled", "locked", "front", "why", "actions": [{"id", "label", "icon", "sub", "confirm", "warn", "group"}]}` |
| host → device `MSG deck` | the same, when the front app, the lock or the deck changes |
| device → host `REQ act {"id", "confirmed"}` (1 s) | `{"ms"}`, or `REMOTE` with the reason ("Your Mac is locked."), or `REMOTE` with `{"message", "needs": {"pane", "app", "message"}}` when a permission is off, or `DENIED` |
| the deck's `controls` | `[{"id", "label", "icon", "value"}]`, value 0…1; empty: no sound or dial page |
| device → host `REQ set {"id", "value"}` (1 s) | `{"value"}`; the device sends one at a time, the newest value next, never queued |
| device → host `REQ settings {"pane"}` | System Settings opened at that pane (accessibility, automation, localNetwork) |
