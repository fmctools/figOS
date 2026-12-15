# Wi-Fi setup without a terminal

A device joins a Wi-Fi network from a computer's browser or from a phone, with no terminal. This note describes the
flow, the screens and the RAM budget. The measured numbers are at the end.

Two ways in, one service under both:

1. **From a computer: Improv Wi-Fi over serial** (improv-wifi.com/serial), on the USB console. The web installer asks for
   the network after it flashes; `bin/figos-board wifi` uses it too. No restart: the device joins and says whether it
   worked.
2. **From a phone: a protected hotspot, two codes.** Settings › Wi-Fi › Use your phone. The device starts a WPA2
   hotspot whose password is new each time. Code 1 (a Wi-Fi QR code) joins the phone to it. Code 2 (the URL
   http://192.168.4.1/) opens the setup page, which lists the networks; the device joins the one picked, then stops the
   hotspot. Two codes, because no QR payload both joins a network and opens a page, and a phone opens its sign-in sheet
   when it decides: iOS opened it 10 s after joining in one test, 80 s in another, and not at all in others. When the
   sheet does open, code 2 isn't needed.

## The network service (core/net.c, core/net_saved.c)

- **Saved networks:** up to 4, newest first. Slot 0 is the old `ssid` / `pass` (so `figos-board wifi`, a product's own setup
  and every device in use keep working); slots 1–3 are `ssid.1` / `pass.1` … Every `pass*` key is a console secret
  (`get` prints "(set)", the log ring redacts the value). A network joined again moves to slot 0; a fifth drops the
  oldest. Forget removes one and closes the gap.
- **Wi-Fi always starts** at boot, also with no network saved, so Improv and the hotspot find it running and the RAM
  layout is the same on a new device as on one in use.
- **States** (net_state): none saved · joining NAME · connected to NAME · failed (wrong password, not found, other) with
  the next try's time · setup (the hotspot runs).
- **Backoff:** a lost connection is retried at once, then after 2, 5, 15, 30, 60, 120 and then every 300 s. After 3
  failures in a row on one network the next saved one is tried. A join that works resets it. Settings shows the
  reason and the time to the next try, and "Try now" skips the wait.
- **Trying a new network** (net_try: Improv and the hotspot): the current network is left, the new one is joined (two
  attempts, 30 s at most). Joined: it is saved first (on the frame loop: flash writes need a task with its stack in
  internal RAM) and reported only once saved. Not joined: the reason (Improv error 3; the page says which), and the
  saved network is joined again.

## Improv over serial (core/improv.c, in core/console.c's read loop)

- Bytes from USB go through the Improv reader first. `IMPROV` starts a packet; any other byte, or a prefix that turns
  out not to be one, goes on to the console as before, so `set name Ida` still works.
- Version 1 and the checksum are checked; a bad packet gets error 1 (invalid), an unknown command error 2.
- RPC 1 Wi-Fi settings: state Provisioning, net_try, then state Provisioned and the RPC result (no URL: the device has
  no web page of its own), or error 3 (unable to connect) and state Ready.
- RPC 2 current state; RPC 3 device information (`figOS`, the version, `ESP32-S3`, the device's name); RPC 4 scanned
  networks (name, signal, secured), for the page's network list.
- Replies are written as one `write()` each, after a flush, so a log line from another task can't land inside one.
- The join runs while the console keeps reading (improv_poll in the loop): the console isn't blocked for up to 30 s.
- The packet buffer is in PSRAM and wiped after each packet; nothing logs the password.

## The hotspot (core/portal.c, core/portal_http.c)

- **Name and password:** `figOS-XXXX` (the last two bytes of the MAC), WPA2-PSK, one station at a time. The password is
  12 random characters from `abcdefghjkmnpqrstuvwxyz23456789` in three groups (`k7mq-4xtp-93hd`, the hyphens are part
  of it): about 59 bits, made by the hardware RNG each time the hotspot starts, never stored or logged.
- **Before it starts:** the device leaves its network (no reconnects while setup runs), and with it every TLS session
  and Link's connections; Link dials nothing while setup runs. Then Wi-Fi goes to AP+STA mode, and the AP's DHCP server
  hands out 192.168.4.1 as DNS. No captive-portal option (RFC 8910, option 114): it names an RFC 8908 API, which must be
  HTTPS with a trusted certificate, and the device can't have one. The AP's interface is made once and kept, so the
  hotspot can start again in the same session.
- **The portal:** one task (stack in PSRAM, it never writes flash) with a UDP socket on 53 (every A question answered
  with 192.168.4.1; one question, class IN, or no answer) and a TCP socket on 80 serving up to 3 connections at once.
  Each is read as its bytes come, so a phone's idle spare connection holds up nothing; one that hasn't sent a whole
  request in 2 s is closed, and a request over 2 KB is refused (a 413, which the phone may see as a reset). Every
  response has an exact Content-Length (a HEAD gets the headers alone) and closes. Each request is logged with its Host, user agent and time since the connection
  opened, never its body. Pages: `/` (the networks found as links, "Other network…", "Look again"), `/n?s=NAME` (that
  network's password, Show password, Join; or a name field for Other network), `POST /join`, `/status` (refreshes
  itself every 2 s). A request for another name (a phone's check, `captive.apple.com/hotspot-detect.html`) gets `/`
  itself with 200, as ESPHome answers; every link and form on it carries 192.168.4.1, and actions are taken only on
  that Host with the form's nonce. Other paths on 192.168.4.1 redirect to `/`. Network names are HTML-escaped; the
  form is checked for lengths (name 1–32 bytes, password empty or 8–63). A second Join for the network already being
  joined (a double tap) goes to `/status`; Join turns into "Joining…" when tapped.
- **Joining from it:** the device tries the network on its STA side while the hotspot stays up. Joined: the page says
  so, the device's screen says "Connected", and the hotspot stops 5 s later. Not joined: both say why, and the phone
  can try again. Joining can move the hotspot's channel to the network's, which drops the phone for a moment; the
  device's screen always shows the outcome.
- **It stops** when its screen leaves (back, the launcher, the screen locked), after a join, or 10 minutes after it
  started. The screen stays on while it shows (the password is on it).
- **When it can't fit:** it starts only when the free internal RAM is above the floor plus the hotspot's measured cost
  (below); else the screen says how much it needs and how much is free, and nothing is started.

## The screens (sys/wifi_ui.c)

Settings › Wi-Fi, a list as Settings' other pages:

| Row | What |
| --- | --- |
| Header | Wi-Fi |
| The current network (a button) | its name; "Connected", "Joining", "Wrong password · next try in 30 s", "Not found · next try in 2 min", or "No network saved". Opens the network's page. |
| Saved networks (a sub-header, then a button each) | every other saved network. Each opens its page. |
| Use your phone (a button) | "Scan a code, pick your network" |
| A note | "Or connect this device to a computer by USB and run figos-board wifi there." |

A network's page: the header is its name; a card says its state (connected, its address and signal; or saved, or why
it failed); "Join now" when it isn't the current one, "Try now" when it failed; the EdgeButton is Forget, with an
AlertDialog ("Forget NAME?", "The device leaves this network and won't join it again.").

Use your phone: one screen whose content follows the setup, top to bottom in reading order:

| Step | The screen |
| --- | --- |
| Starting | the loading indicator, "Getting ready" |
| Code 1 | "1 of 2", "Join figOS-XXXX", the Wi-Fi QR code (`WIFI:T:WPA;S:…;P:…;;`), "Scan with your camera", the password, "It has no internet" (the phone will warn of that; it's right) |
| The phone joined | the loading indicator, "Phone connected", for 1.5 s once the phone has an address: the change must show |
| Code 2 | "2 of 2", "Open setup", the QR code of http://192.168.4.1/, "Pick your home Wi-Fi", "192.168.4.1" |
| The phone left | code 1 again, titled "Your phone left. Scan again" |
| Joining | the loading indicator, "Joining NAME", "Your phone may drop off for a moment." |
| Refused | code 2 again, titled with the reason ("Wrong password"); the page says it too. If the phone dropped off (the join moves the hotspot's channel), code 1 again, titled with the reason |
| The hotspot stopped (its 10 minutes) | an error disc, "The hotspot stopped", "Go back and start again.", and Back |
| Joined | a ConfirmationDialog "Connected", then back to Wi-Fi |
| Not enough memory, or it didn't start | an error disc, the reason, what to do, and Back as the EdgeButton |

Back (a swipe right) stops the hotspot from any step.

## The console and the simulator

`wifi` (state as JSON), `wifi open`, `wifi phone [force]`, `wifi stop`, `wifi retry`, `wifi join N`, `wifi forget N`,
`wifi ram` (the board's measurements above). In the simulator `console wifi sim up | joining | wrong-password |
not-found | lost | phone | phone-left | no-ram | try NAME|PASSWORD` plays the network (tools/host/src/net_host.c); the
page itself is the board's code (portal_http.c). Scenario: tools/host/scenarios/p11-wifi.scn.

## The RAM budget

Internal RAM is what Wi-Fi, lwIP and the panel's DMA bands share. With an extra app compiled in and Wi-Fi up the Waveshare runs at
25–28 KB free (lowest 26 KB in use; FIG_INTERNAL_FLOOR, 30 KB, is a warning line it is already under). Setup takes
away the station's connection (and with it an app's long poll, the HTTPS client and Link's sessions, which Link closes
while setup runs) and adds the AP's interface, its DHCP server, a phone and three sockets.

**The rule:** the hotspot starts only when, once the station has left its network, at least 24 KB of internal RAM is
free: 4 KB for the hotspot (3.6 KB measured at its lowest, below) and 20 KB kept free under it. Nothing in setup needs
a TLS session, which is what the 30 KB floor is for. Under 24 KB the screen says "Not enough memory", with both
numbers, and points to the computer (Improv); nothing is started. `wifi phone force` on the console skips the check,
to measure.

### Measured on the board (2026-11-09, Waveshare 1.75C running a firmware larger than the reference one, `wifi ram`)

Free internal RAM after each step, in bytes; the lowest is sampled every 200 ms while the hotspot runs. Two runs, on
two boots (the board's baseline differs by about 2 KB from boot to boot).

| Step | Run 1 | Run 2 |
| --- | --- | --- |
| Before (Wi-Fi joined, the app polling its server) | 27 035 | 24 935 |
| The station left its network | 27 391 | 25 963 |
| The AP's interface made | 27 287 | 25 863 |
| AP+STA mode | 25 203 | 23 759 |
| The AP configured (WPA2, one station) | 25 171 | 23 691 |
| DHCP (DNS and captive-portal URL offered) | 24 875 | 23 747 |
| Networks scanned | 25 171 | 23 711 |
| DNS and HTTP listening | 24 843 | 23 379 |
| A phone joined (and got its address) | 24 723 | 23 215 |
| The page served | 24 703 | 23 215 |
| A join from the page (failed in run 1, joined in run 2) | 24 747 | 23 163 |
| **Lowest while it ran** | **23 911** | **22 823** |
| Stopped (back to the station) | 27 203 | 25 599 |

On the CrowPanel with figOS alone (no extra app) the same steps went from 137 647 to 135 103 free (2.5 KB, a phone not
yet joined): the hotspot's cost is the same there; that board has 135 KB to spare.

So the hotspot costs 3.1–3.6 KB of internal RAM at its lowest against what was free once the station had left, and
it gives it all back when it stops. AP+STA mode is most of it (2.1 KB). Nothing failed and nothing was refused at
22.8 KB; the largest free block stayed at 16 KB or more.

The "phone" in these runs was the CrowPanel (an ESP32-S3 on figOS) with a test-only HTTP command: it read the
hotspot's QR code from a board shot, joined over Improv, fetched the captive checks (302 to the page), the page, a
POST without the form's nonce (refused), one to another host name (400), and one with it to a test network of its
own, which the 1.75C joined, saved, and left the hotspot for 5.7 s later. A real phone is still to try.

## Fixes found by reading the code

A read-only pass over the network code found these problems, and each is fixed: the portal bound to every interface (now the AP's address only); no check
that a POST came from the page (now its Host must be 192.168.4.1 and the form carries a nonce made at each start;
the rescan is a POST); a failed esp_wifi_connect left the backoff without a timer; `pm.listen` read from flash on the
event task; an ignored leave clearing "connecting"; a saved try that dropped before it was saved; a forget during
setup ending setup; a read past a trailing `%` in the form; the hotspot's password left in the screen's rows after
it stopped; the status naming the failed network after the next one was chosen.

## On the combined build (2026-11-09, with installed apps and the time)

On the Waveshare 1.75C running a firmware larger than the reference one: Settings › Wi-Fi shows the saved network "Connected", the saved list and "Set up
from a phone" as before. `bin/figos-board wifi` over Improv: the state (4, provisioned), the device information
(`figOS`, 0.1.0, ESP32-S3, its name), a scan (6 networks), and a join of a network that doesn't exist, which answered
"the board couldn't join that network" in 5 s, went back to the saved network (`wifi`: up, slot 0, 1 saved: nothing
new saved). A join with a real password wasn't repeated (a real password isn't typed by an agent). On the CrowPanel
(figOS alone) the same build: Wi-Fi up, Improv state and information, the Wi-Fi screen; 135 KB internal RAM free at its
lowest.
