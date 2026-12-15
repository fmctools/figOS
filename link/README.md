# figOS Link: the developer kit

figOS Link gives a figOS app a computer side. The device owns the pairing, the keys, the per-app grants and the
transport; your own program on a computer (a "host app") speaks an open protocol to it. There is no figOS companion
app: you write the host, usually with the reference library here. Protocol: `SPEC.md`.

| Piece | Where |
| --- | --- |
| The protocol, normative | `SPEC.md` |
| Test vectors (Noise's published ones, Link's pairing and session transcripts, frames) | `vectors/` |
| `@figos/link`, the reference library for Node (TypeScript, no build step) | `js/` |
| `figlink`, the same for Python (standard library only) | `py/` |
| The smallest host: pairs, serves `hello`, answers `ping`, pushes the time | `examples/hello/` |
| The Controller host: a deck of actions on the Mac for the figOS app Controller | `examples/controller/` |
| The Notes host: notes from the figOS app Notes into Apple Notes or a Markdown folder, voice transcribed on the Mac | `examples/notes/` |
| The Home host: Apple Home on the device through figOS Home, a HomeKit bridge app on the Mac | `examples/home/` |
| A fake device from the firmware's own code: pair a host with it, run the conformance checks, play a script | `bin/figos link test` (`tools/link/figlink.c`) |
| The simulator as a device on the LAN | `bin/figos sim --link` |
| The device side for app developers | `AGENTS.md`, "Give your app a computer side"; `components/figos/include/fig_link.h` |

## Setup

Do these steps in order, from the root of this repository.

1. Install Node.js 23.6 or newer. Hosts are TypeScript, and Node.js runs TypeScript directly from version 23.6 on.
2. Install the library's dependencies once with `cd link/js && npm install`.
3. Put your host in its own folder under `link/examples/`, beside the examples. The import in the page below is relative
   to such a folder, because `@figos/link` isn't published to npm.
4. On Linux, pass `keyStore: "file"` to `Host.open`. The library keeps the host's key in the Keychain on macOS and in a
   DPAPI file on Windows. Linux has no default store, so without the option `Host.open` stops with an error. The
   `"file"` store keeps the key in a file that only your user can read (mode 0600). The examples don't pass it, so add
   it to their `Host.open` call before you run them on Linux.

```ts
const host = await Host.open({ appId: "dev.example.notes", name: "Notes host", keyStore: "file" });   // on Linux
```

The Python library takes the same option as `key_store="file"`.

## A host in a page

```ts
import { Host, LinkError, Errors } from "../../js/src/index.ts";   // from a folder in link/examples/ (Setup, step 3)

const host = await Host.open({ appId: "dev.example.notes", name: "Notes host" });   // its key: the Keychain, made once
host.serve("notes", {
  caps: ["notes.apple"],
  onRequest: async (r) => {                                     // r.path, r.body, r.json(), r.msgId, r.leftMs()
    if (r.path === "list") return { titles: await titles() };   // bytes, a string, or an object sent as JSON
    throw new LinkError(Errors.UNKNOWN_PATH);                    // a status the figOS app gets as FIG_ERR_*
  },
  onMessage: (m) => addNote(m.text(), m.msgId),                 // msgId: your idempotency key for side effects
  onConnect: (w) => host.send(w.id, "notes", "hello", "{}"),
});
await host.start();                                             // listens, advertises _figlink._tcp
await host.pair({                                               // the device: Settings › Connected devices › Pair
  onCode: async (code, device) => askUser(`Does ${device.name} show ${code}?`),   // your UI; only a yes confirms
});
```

`host.request(deviceId, app, path, body, { timeoutMs })` asks the figOS app something; `host.devices()`,
`host.connected(id)`, `host.forgetDevice(id)` (durable: the device is refused from then on). Messages and requests are
live (`OFFLINE` when the device isn't connected; it connects when its app needs you, usually when the app is open).

What the library does so you don't get it wrong: `pair()` waits for your `onCode` to say yes; the key is per
installation in the Keychain (on Windows: a file encrypted with DPAPI for the user, `keyStore: "dpapi"`, the default
there; a 0600 file only with `keyStore: "file"`, or your own store) and a failing store stops
rather than writing it somewhere weaker; requests past their deadline never reach your handler; sessions, handshakes,
queued records and requests are bounded.

## Durable messages (L2, SPEC §5.8)

What a device queues while your host is away (a note made while the Mac slept) arrives when it connects, in order, at
least once; the library records on disk what it handled before it acknowledges, and drops resends by number, so
`onMessage` sees each once (unless the host crashed between your side effect and that record: use `m.msgId`).

```ts
host.serve("notes", {
  onMessage: async (m) => {                     // m.durable, m.kind, m.leftMs(); a file: m.file.meta, m.body the whole file
    await spool(m.msgId, m.body);               // return: acknowledged. throw LinkError(Errors.BUSY): sent again later
  },
});
host.queue(deviceId, "notes", "note/saved", { id }, { ttlMs: 7 * 86400e3 });   // kept on disk until the device has it
host.on("acked", (e) => …); host.on("expired", (e) => …); host.outbox();
```

## Testing a host without a board

```bash
bin/figos link test pair            # a fake device in pairing mode on port 7790; pair your host with 127.0.0.1:7790
bin/figos link test check --app ID  # the conformance checks (SPEC §9) against the host it paired with
bin/figos link test run FILE        # a script of device-side traffic (examples/hello/hello.figlink, durable.figlink)
bin/figos sim --link                # or the whole simulator as a device: Settings › Connected devices › Pair
```

`cd js && npm install && npm test` runs the library's tests: the Noise vectors, Link's vectors byte for byte, a whole
exchange over TCP, refusals, and the firmware's own code (figlink) against the library. `cd tools/link && make test`
runs the C side: the Noise vectors, Link's vectors, and 20,000 malformed inputs under AddressSanitizer.

## Staying connected

What `@figos/link` does so a device finds its host every time, and what the device does when it can't:

- **The same port across restarts.** A host keeps the port it listened on last time (`dataDir/port.json`) and listens
  there again, so the address the device cached is still right; only when another program took it does it get a new
  one (and the device finds that through DNS-SD). Pass `port` to choose one yourself, `port: 0` for a new one each start.
- **Keepalive.** The device pings after 3 s of silence and drops a session silent for 30 s; the host pings after 4 s and
  drops one silent for 35 s (TCP keepalive on top). A drop is dialled again at once while the device's app is in front.
- **Logged when it goes wrong.** Every event-loop stall over 100 ms is logged ("the event loop stalled for 2300 ms":
  nothing read the device meanwhile; keep slow work in child processes with timeouts), and every gap of over 5 s
  between a device's records; `host.health()` counts both and the sessions closed for silence.
- **The device says what's wrong** (`fig_link_status` in AGENTS.md): the Mac answers but the host isn't running ("Open
  Notes Host on your Mac"), the Mac is asleep (it tries to wake it: DNS-SD, which a Bonjour Sleep Proxy answers, a dial
  to the host's port, and Wake-on-LAN to the hardware address the host gave in HELLO), another Wi-Fi, stopped
  answering, or the device's own Wi-Fi, each with its one fix. HELLO's `where` (SPEC §5.3) is what makes those words
  exact: the library fills it in.
- **No App Nap, no Terminal.** A host that's a menu-bar app (below) holds an activity that keeps App Nap off and runs the
  host at user-initiated priority; a host left in a Terminal window can be napped, closed with the window, or forgotten.

## A Mac app in one command

Any host becomes a double-clickable menu-bar app:

```bash
node link/js/mac/make-app.ts link/examples/notes            # → ~/Applications/Notes Host.app (--out DIR, --open)
```

The host's folder has an `app.json`: `name` ("Notes Host": what the device tells the user to open), `id` (the bundle id:
use the host's `appId`, so its key and pairings carry over), `entry` (its script), and optionally `settings` (the
System Settings pane it needs: `automation`, `accessibility` or `localNetwork`), `why` (the line macOS shows when it
asks for Automation) and `symbol` (an SF Symbol for the menu bar and the icon). `link/examples/notes/app.json` and
`link/examples/controller/app.json` are the examples.

What you get (`link/js/mac/HostApp.swift`, built with the Command Line Tools' `swiftc`, no Xcode project):

- a menu-bar item: each paired device, connected or not; a switch per device if the host has one (`host.appSwitch`,
  the Controller's "Can control this Mac"); Pair a Device… (the code to compare comes up in a dialog); Forget This
  Device…; Start at Login (off until the user turns it on: `SMAppService`); Open Automation Settings… (the pane the host
  needs); Show Log (`~/Library/Logs/figOS/<App>.log`); Quit;
- macOS asks for Automation, Accessibility and the local network in the app's own name, and lists the app in System
  Settings, not Terminal;
- no App Nap; the host restarted when it exits (1 s, then up to 30 s apart) and stopped when the app quits;
- the host and `@figos/link` copied into the app (it keeps working while you edit the repository: build again to update),
  run by Homebrew's `node`;
- signed with your Apple Development certificate when the keychain has one (macOS keeps the permissions across
  rebuilds), else ad hoc (allow it again after a rebuild).

Inside the app, `Host.start()` notices `FIGOS_LINK_APP=1` and talks to the menu over stdout/stdin
(`link/js/src/app.ts`); outside it, nothing changes. Open the app with Finder or `open`: started from a terminal's
command line, macOS would charge its permissions to the terminal.

## What the Mac apps run on

- **Platform:** macOS 13 or newer, Apple silicon or Intel. The launcher is universal; `--arch arm64` builds Apple silicon only and the summary line says which you got.
- **Runtime:** the Mac's own Node.js, 23.6 or newer (`engines` in `js/package.json`; hosts are TypeScript run directly, which needs it). `make-app.ts` refuses a Mac without it. The app records the paths it found, Homebrew's first, so upgrading Node.js with Homebrew keeps working; removing it stops the host, and the menu says "Node.js isn't installed". The app holds no Node.js of its own.
- **Distribution:** you build the app on the Mac that runs it. It's signed with your Apple Development certificate or ad hoc, and not notarised, so a copy sent to another Mac is stopped by Gatekeeper.
- **Upgrades:** building again replaces the app in place and keeps its bundle id, so its key and paired devices stay. Pairings and the durable queue live outside the app (the host's data folder and the Keychain). With an ad hoc signature macOS asks for the permissions again.
- **Pair, forget, restart and upgrade** are tested against the simulator with no board: `node link/js/mac/flows.ts`.

## Packaging a host on macOS

A host that needs no macOS permission can be a plain CLI or LaunchAgent. One that sends keystrokes or media keys
(Accessibility), drives other apps (Automation) or needs the Local Network prompt should ship as a signed app or a
signed helper with its own bundle id: macOS names the prompts after the responsible app, so a bare `node` gets them
in the name of the terminal it runs in, and anything else run there shares them. The Keychain item the library makes
with `/usr/bin/security` trusts that tool, so other software running as you can read it too: a signed app should keep
its key through the Keychain API under its own identity. The example hosts run in the foreground in your terminal, or as
apps built with the command above.

## Status

L0 and L1: pairing, sessions over the LAN, live messages and requests, Settings › Connected devices, the
app API, this library, the examples, the conformance tool. L2: durable messages (QUEUE, LATEST) and files,
on the device's flash (a power-safe log, `components/figos/link/lk_store.c`), in both libraries; the Python library;
the Notes app and host. Not yet: items, channels, the relay, BLE, the Swift library.
`@figos/link` is not published to npm.
