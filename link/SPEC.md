# figOS Link protocol 1.0

Status: draft for Link 1.0 (sessions, messages and requests; durable messages and
files, §5.8). Normative: MUST, MUST NOT, SHOULD and
MAY as in RFC 2119. Two implementations follow it and are checked against each other and against the vectors in
`vectors/`: the device's (C, `components/figos/link/`) and the reference host libraries (TypeScript, `js/`; Python,
`py/`).

Link connects a figOS device with programs on computers and phones ("host apps"). The device's user pairs each host
app once, sees a 6-digit code on both screens, and chooses which figOS apps it may reach. After that the device opens
encrypted sessions to the host app when an app needs one, and the two exchange messages and requests for the apps
granted.

## 1. Roles and identities

- **Device**: one per device. A static X25519 key pair (its identity), made once from a true random source and kept in
  the device's secret store. Its **fingerprint** is the first 8 bytes of SHA-256 of the public key, written as 16
  upper-case hex digits and shown in groups of four (`3A7C 91D2 0B44 E815`). Its **name** is `figOS-` and the first four
  digits (`figOS-3A7C`).
- **Host app**: any program speaking this protocol. One static X25519 key pair per installation, made on first run and
  kept in the platform's secret store (§7.2). It declares a **name** (1–47 bytes of UTF-8) the user sees, which is a
  label: nothing verifies it.
- **App ids** name figOS apps: 1–23 bytes of `a-z 0-9 . _ -`. A host app serves one or more of them.

## 2. Cryptography

| Use | Primitive |
| --- | --- |
| Key agreement | X25519 (RFC 7748). An all-zero result is a fatal error. |
| Encryption | ChaCha20-Poly1305 (RFC 8439); nonce = 32 zero bits ‖ the 64-bit counter, little-endian (Noise's ChaChaPoly) |
| Hash | SHA-256, HMAC-SHA-256 (RFC 2104), Noise's HKDF |
| Handshakes | The Noise Protocol Framework, revision 34: `Noise_XX_25519_ChaChaPoly_SHA256` (pairing) and `Noise_IK_25519_ChaChaPoly_SHA256` (sessions). `Noise_XXpsk3_25519_ChaChaPoly_SHA256` is reserved for QR pairing (L4). |

`Split()` MAY compute HKDF(ck, empty, 3); its first two outputs are Noise's transport keys, and the third is the
pairing's confirmation key `kc` (§4.5). Nothing app-level is sent in handshake payloads except the version answer in
IK's second message (§5.1).

## 3. Transport

### 3.1 Records over TCP

Every unit on a TCP connection is a **record**: a 2-byte big-endian length (1…65535), then that many bytes. The first
record a client sends is its **preamble**, in clear; then Noise handshake messages, one a record; then transport
messages, one a record. A record longer than 4,124 bytes (a frame's 12-byte header, 4,096 bytes of payload and a
16-byte tag) MUST close the connection, except handshake records, which are at most 256 bytes.

### 3.2 Who connects

| What | Listener | Client |
| --- | --- | --- |
| Pairing | the device, on TCP port 7790, only while its pairing window is open (§4.1) | the host app |
| Sessions | the host app, on a port its OS picks | the device |

A host app SHOULD be reachable at the address and port it gave at pairing; when it moves, the device finds it again by
DNS-SD (§6).

## 4. Pairing

### 4.1 The window

The user opens it on the device (Settings › Connected devices › Pair). It lasts 2 minutes, takes one pairing connection
at a time, and closes when its screen closes. Every failure after the device's commitment (a mismatch, a timeout, a
dropped connection, an ABORT) counts; after 3, pairing is locked for 60 seconds, across reboots.

### 4.2 Preamble and handshake

The host app connects and sends the preamble `"figlink-pair"` (12 ASCII bytes) ‖ `0x01` (13 bytes), which is also the
prologue. Then Noise XX with the host app as initiator: `-> e`, `<- e, ee, s, es`, `-> s, se`, every payload empty
(a non-empty payload fails the pairing). After Split the host app sends with the first key and receives with the second;
`h` is the handshake hash.

### 4.3 Messages

Each transport message is one kind byte and a body:

| Kind | From | Body |
| --- | --- | --- |
| 1 REQ | host | JSON: `{"name", "computer", "platform", "port", "apps": [{"id", "caps": [string]}], "lib"}`, at most 1,000 bytes |
| 2 COMMIT | device | `Cw` (32 bytes) ‖ JSON `{"name", "os"}` |
| 3 NONCE | host | `Nm` (16 random bytes) |
| 4 REVEAL | device | `Nw` (16 bytes) |
| 5 CONFIRM | both | the sender's MAC (32 bytes); the device's is followed by JSON `{"granted": [app ids]}` |
| 6 DONE | host | empty: it kept the device (pending, §4.6) |
| 7 STORED | device | empty: it stored the host app |
| 15 ABORT | both | one reason byte: 1 declined, 2 timeout, 3 commitment, 4 bad message, 5 busy, 6 MAC |

`port` is the TCP port the host app takes sessions on (0 when it doesn't know yet). Capability strings and paths follow
§5.5's path rules. Names on screen MUST have control and bidirectional-override characters removed.

### 4.4 Order and deadlines

REQ → COMMIT → NONCE → REVEAL; then each side sends CONFIRM once its own user accepted the code (either order); the host
app sends DONE after it has sent its CONFIRM and checked the device's; the device stores the host app and sends STORED.
Anything else, out of order or after a failure, aborts. Each protocol step MUST arrive within 10 seconds; the users'
decisions get the rest of the 2-minute window. Either side MAY send ABORT at any time before STORED.

### 4.5 The values

```
Cw   = SHA-256("figlink-commit" ‖ h ‖ Nw)
V    = SHA-256("figlink-sas" ‖ h ‖ Nm ‖ Nw)
code = (the first 4 bytes of V as a big-endian unsigned integer) mod 1,000,000, 6 decimal digits with leading zeros
MAC  = HMAC-SHA-256(kc, "figlink-confirm" ‖ role ‖ h ‖ code)     role: "W" (device) or "H" (host), code: 6 ASCII digits
```

Strings are ASCII without a terminator. The device commits to `Nw` before it sees `Nm`, and the host app reveals `Nm`
before it sees `Nw` (the order of Bluetooth's numeric comparison), so a party in the middle, who runs two handshakes
with two different `h`, can make the two codes equal only by chance (about 10⁻⁶ an attempt, 3 attempts a minute).
The host app MUST check `Cw` against `Nw`. Both sides MUST show the code and MUST NOT send CONFIRM until their user
accepted it.

### 4.6 What each side keeps

The host app keeps the device as **pending** when it sends DONE and keeps it for good on STORED, or when the device opens
a session within 60 seconds (a lost STORED); otherwise it drops it. The device stores the host app only after DONE, and
only sends STORED once its store has it. Each side keeps the other's public key; the device also keeps the host app's
name, computer, the address it connected from and its session port, and per requested app the capabilities and
whether the user granted it.

## 5. Sessions

### 5.1 Handshake

The device connects and sends the preamble `"figlink"` (7 ASCII bytes) ‖ transport kind (1 byte: 1 TCP, 2 WebSocket
relay, 3 BLE) ‖ n (1 byte, ≥ 1) ‖ n × (major, minor) versions it speaks, newest first. The preamble is the prologue: a
change by anyone in between fails the handshake. Then Noise IK with the device as initiator (it knows the host app's
key): `-> e, es, s, ss` with an empty payload (non-empty: the host app closes), `<- e, ee, se` with a 2-byte payload,
the version chosen: the host app's highest major that the device offered, with minor = min(both minors), or `0 0` when
none is common (the device then tells its user which host app to update).

After reading the first message the host app knows the device's key: it MUST close the connection without answering when
that key isn't a device it paired with (or one it forgot). It SHOULD limit handshakes per address (30 a minute) and at
once (8), before any DH.

Then the device sends with the first transport key, the host app with the second.

### 5.2 Frames

Every transport message carries one frame:

```
byte 0     version (4 bits, 1) ‖ type (4 bits)
byte 1     flags
byte 2     app: an index from the HELLO table (0: the system)
byte 3     reserved: 0 when sent, ignored when read
bytes 4–7  id (big-endian): a request id, a message's low 32 bits
bytes 8–9  ref (big-endian): a status or error code
bytes 10–11 len (big-endian): the payload's length, exactly the bytes that follow
payload    0…4,096 bytes
```

A frame whose length field disagrees with the record, or whose version isn't 1, MUST close the session.

| Type | | Payload |
| --- | --- | --- |
| 0 HELLO | §5.3 | JSON |
| 1 MSG | a message | id_hi (4 bytes BE) ‖ path length (1 byte) ‖ path ‖ body; durable (flags bit 1): §5.8 |
| 2 ACK | a durable message handled (§5.8) | stream (4 bytes BE) |
| 3 REQ | a request | timeout in ms (4 bytes BE) ‖ operation id (8 bytes BE) ‖ path length ‖ path ‖ body |
| 4 RSP | its answer: same session, app and id; ref = status | body |
| 12 ERR | a frame refused: id = its id; ref = code | UTF-8 text, optional |
| 13 PING | flags bit 0 set: the answer (PONG), same id | empty |
| 5–11 | ITEMS, CURSOR, CHAN_* (L3: items, channels) | |

A live message's id is `id_hi << 32 | id`: `id_hi` is the sender's boot or process epoch, `id` counts. It is unique per
sender, so a receiver can use it as an idempotency key. A request's frame `id` only pairs it with its RSP in that
session; its **operation id** names the operation: the sender makes it (its epoch and a count, or the id of an operation
it repeats on purpose), and the receiver's app sees it as the message id, so it can drop a repeat across sessions and
restarts. A durable message's id is `stream << 32 | seq` (§5.8).

### 5.3 HELLO

The device sends HELLO first; the host app answers with its own; no other frame may come before either (a session that
breaks this closes).

```json
device → host  {"link":[1,0], "device":"figOS-3A7C", "os":"figOS", "apps":[{"id":"controller","i":1,"v":1}], "features":[], "time":1792392233}
host → device  {"link":[1,0], "name":"Controller host", "computer":"Sam's MacBook Pro", "serves":[{"id":"controller","caps":["controller.deck"],"v":1}], "features":[],
                "where":{"app":"Controller Host", "login":false, "ip":"192.0.2.10", "mask":"255.255.255.0", "mac":"02:00:00:00:00:01"}}
```

`where` (optional) is what the device needs to say what's wrong when this host app can't be reached later:
`app`, the name of the app it runs in (the device says "Open Controller Host on your Mac"; null: none), `login`, whether
that app starts at login, and the computer's address on the interface the session came in on (`ip`, `mask`, and `mac`,
its hardware address, for Wake-on-LAN). It travels inside the encrypted session, to paired devices only.

`apps` lists the figOS apps this host app may reach now, each with its index `i` (1…255, the frames' `app` byte) and
its own message version `v`. `serves` lists those the host app serves, with capabilities. Unknown fields are ignored.
A frame for an index not in the table is refused (`UNKNOWN_APP`).

### 5.4 Keys and lifetime

Each direction calls Noise's `Rekey()` before its message number 10,000, 20,000, … (counted from 0, so the nonce isn't
reset). A session lasts at most an hour: the device closes it at 60 minutes and the host app at 61; a new handshake
follows when one is needed. The device sends PING after 3 seconds without sending and closes after 30 seconds without
receiving; the host app sends PING after 4 seconds without receiving and closes after 35 (the other side answers every
PING at once, so a live session is never silent for long; the 30 s let a weak link's gaps pass without a new handshake).
Older peers (PING after 10 s) still keep these sessions up.

### 5.5 Paths, messages, requests

A path is 1…47 bytes of `a-z 0-9 . _ - /`, in segments separated by single `/`, none empty, `.` or `..`. Paths are
the app's own namespace. A **message** (MSG) is delivered at most once, live: a sender without a session fails at once.
A **durable** message (§5.8) is kept by its sender until the receiver acknowledges it, and is delivered at least once.
A **request** (REQ) MUST be answered with one RSP before its timeout, and the receiver MUST NOT start acting on it after
its deadline. A timeout outside 1…60,000 ms is refused with `EXPIRED`, and the app never sees the request. A sender MUST
take only the RSP or ERR with the session, the app and the id of its request as its answer; any other it drops. A sender
keeps at most a bounded number of requests waiting (the device 4 per app, the libraries 64 a session).

**What a deadline measures.** The timeout is relative: the receiver's deadline is the moment the frame arrived plus the
timeout, on its own monotonic clock. The sender's wait starts when it sends. So the two differ by the time in transit: a
request that took 400 ms to arrive may still be acted on up to 400 ms after a sender with the same timeout gave up.
Nothing here says an action is fresh to the millisecond; a sender that hears nothing in time MUST treat the outcome as
unknown and MUST NOT retry an action on its own, and an action that must not run late needs a timeout small enough for
that. Receivers and senders MUST NOT use a wall clock for these deadlines: a corrected clock must move none of them.

### 5.8 Durable messages and files (feature `durable`)

Durable messages are what a sender keeps until the other side has them: a note captured while the computer sleeps, the
newest state of something. They are delivered **at least once**, in order per peer and app, and a receiver drops
resends by sequence number, so the app sees each one once unless the receiver crashed between handling it and recording
that it did. Both sides name `"durable"` in HELLO's `features` to use them; without it neither sends a durable frame,
and a sender keeps its durable messages until a session with a peer that names it.

**Two kinds.** QUEUE: every message, in order. LATEST: only the newest per path is kept; a new LATEST replaces a
pending one for the same path, which is never sent again, and goes at the end of the queue with the next number (a
replaced message can't keep its number: the receiver may already have it).

**Streams and numbers.** A sender numbers its durable messages per peer and per app, in a **stream**: a random 32-bit
value other than 0, made when it first has something durable for that peer and app and made again whenever it loses or
resets that state (a new pairing, an app revoked and granted again, a reinstall). In a stream, messages are numbered
1, 2, 3, … (`seq`), kept across restarts and never reused, even for a message that was dropped. A durable message's id
is `stream << 32 | seq`: the same for every resend, so a host app uses it as the key that makes its side effects
idempotent. A sender sends a stream's messages in `seq` order and MAY skip numbers (a message that expired, was
replaced, or was dropped before it was sent).

**The frame.** MSG with flags bit 1 (`0x02`, DURABLE), the app's index, `id` = seq, `ref` 0. Payload:

```
stream     4 bytes BE
kind       1 byte: 1 QUEUE, 2 LATEST
expires    4 bytes BE: the deadline in UTC seconds; 0 when the sender gives none in UTC
left       4 bytes BE: seconds the message had left when it was sent; 0xFFFFFFFF: it never expires (QUEUE only)
path       1 byte length ‖ path (§5.5)
body       the rest
```

**Files.** A file is a durable message whose body is sent in chunks: flags `0x02 | 0x04` (FILE), every chunk with the
same stream and `seq`. After the path each chunk has `total` (4 bytes BE: the file's length, 1…1,048,576) ‖ `offset`
(4 bytes BE) ‖ meta length (2 bytes BE) ‖ meta (a small description of the file, ≤ 512 bytes, usually JSON; only in the
chunk at offset 0, length 0 in the others) ‖ data (≥ 1 byte). A sender sends a file's chunks in order from offset 0,
each at the sum of the data before it, with no other durable frame of that app between them. A receiver that gets a
chunk at an offset it doesn't expect closes the session (`BAD_FRAME`). A receiver MAY refuse a file bigger than it
takes (an ACK with `TOO_BIG` after its first chunk); it drops a partial file when the session ends, and the sender
sends it again from offset 0 in the next session. The app gets the whole file, and its meta, at once.

**ACK.** Type 2, the app's index, `id` = seq, `ref` = an outcome, payload = stream (4 bytes BE). It says: the receiver
has handled message `seq` of that stream **and every message before it in the stream**, and has recorded so durably.
`ref` is the outcome of `seq` itself: 0 (OK), or the code the receiver refused it with for good (`EXPIRED`,
`UNKNOWN_PATH`, `TOO_BIG`, `REMOTE`, `DENIED`); the messages before it are OK unless their own ACK said otherwise.

**The receiver** keeps, per peer and app, durably (a file, flash), the stream `S` it is reading and the highest `seq`
`H` it has handled in it, and for every durable frame:

1. a stream other than `S`: a new stream (the sender started again): `S` := stream, `H` := 0;
2. `seq` ≤ `H`: a resend after a lost ACK: not delivered; an ACK with `id` = `H`, `ref` 0 (for a file, only at its
   offset-0 chunk; its later chunks are ignored);
3. expired (`left` is 0, or `expires` isn't 0, the receiver's clock is valid and past it): not delivered; `H` := `seq`;
   an ACK with `EXPIRED` (a file is judged at its offset-0 chunk, its later chunks then ignored as resends);
4. otherwise delivered to the app (a file once its last chunk is in); `H` := `seq`; an ACK with the outcome.

It records `H` **before** it sends the ACK, and acks in order. The app's handler decides the outcome: taken (it has kept
what it needs: `OK`), refused for good (a code the sender is told), or not now. A receiver that can't take a message now
(its store is full, a failure it expects to pass) records nothing and closes the session without acknowledging it:
nothing after it is handled in that session, and the sender sends it again later. So a local failure never reads as
delivered. A receiver passes the deadline on to the app (arrival + `left`); a
handler MUST NOT act on a message after it.

**The sender** keeps every durable message on storage until its ACK (or until it drops it, below), and:

- in every session where both name `durable`, sends its unacknowledged messages for that peer in `seq` order from the
  oldest; it starts a message only while fewer than 8 are unacknowledged and they hold less than 64 KB, and a file,
  once started, goes to its end at the pace the connection takes it;
- assumes nothing across sessions: at the start of each one it sends again from the oldest unacknowledged;
- takes an ACK for `seq` as acknowledging every message of the stream up to it that went out in this session (a higher
  number, a receiver repeating its high mark or a broken one, deletes nothing still waiting: those are acknowledged as
  they go out again); one for a stream it isn't using is ignored;
- **TTL.** Every durable message has a time to live, or (QUEUE only) none (`left` 0xFFFFFFFF), for what may arrive late
  and is no risk when it does (a note to capture). Before each sending the sender works out `left`; at 0 or less it
  drops the message and tells its app it expired (or, if it already sent it, that the outcome is unknown: the
  receiver may have it). It gives `expires` when its clock is valid. **A device whose clock isn't valid** keeps the
  deadline against its uptime, with its boot count; after a restart, a message with a deadline from an earlier boot is
  sent only when the clock is valid again and the message had a UTC deadline (its `left` worked out from that), and is
  dropped as expired otherwise: the time that went by is unknown, so "never after the TTL" holds. A message without
  expiry survives restarts, a clock that isn't valid, and any wait;
- drops a peer's durable messages for an app at once, never sending them elsewhere, when that app's grant is revoked or
  the peer forgotten; a later grant starts a new stream.

The device's limits (figOS L2): a durable message's body ≤ 3,800 bytes, a file ≤ 512 KB, an app's outbox ≤ its quota
(64 KB by default, at most 1 MB). It takes durable messages from host apps but not files (it acks a file with
`TOO_BIG` at its first chunk).

### 5.6 Codes

`ref` in RSP (status) and ERR: 0 OK, 1 DENIED, 2 OFFLINE, 3 NO_HOST, 4 TIMEOUT, 5 FULL, 6 TOO_BIG, 7 BUSY, 8 EXPIRED,
9 REMOTE (the app failed; its text in the body), 10 UNKNOWN_APP, 11 UNKNOWN_PATH, 12 BAD_FRAME, 13 VERSION.

### 5.7 The system app (index 0)

`MSG sys/forget`, either way: the sender forgot the other. The device deletes that host app; the host app deletes that
device. A host app that forgets a device MUST refuse it from then on. Requests for app 0 are refused (`DENIED`), except
`REQ sys/logs`. Its body is empty or a u32 LE byte cursor. When it comes from a paired host app the user has allowed on
the device, the device answers with its log ring, redacted
(design/os/foundation.md): u32 LE the cursor after this chunk, u32 LE the newest cursor, then up to 3,000 bytes of text.
Read until the first equals the second. Without an approval the answer is `DENIED` and the device asks its user ("Send
this device's logs to …?"); a yes lasts 10 minutes for that host app alone and isn't kept across a restart, so the host
app asks again once the user has answered.

## 6. Discovery (DNS-SD)

| Who | Service | Instance | TXT | When |
| --- | --- | --- | --- | --- |
| device | `_figlink-pair._tcp`, port 7790 | its name (`figOS-3A7C`) | `v=1`, `fp=` its fingerprint | the pairing window only |
| host app | `_figlink._tcp`, its session port | its name and the first four digits of its fingerprint, made unique | `v=1`, `fp=` its fingerprint | while it runs |

The device connects to a host app's cached address first and asks DNS-SD (one query) only when that fails, trying each
instance whose `fp` matches. TXT records are hints: the IK handshake is the check. A user MAY type an address instead.

## 7. Safe defaults (the reference library enforces them)

1. **Confirmation**: pairing stays pending until the host app's own UI says the user accepted the code; no auto-accept.
2. **Keys**: one per installation, in the platform's secret store (the macOS Keychain); a file (0600) only when the
   developer asks; a secret store that fails stops the program rather than storing the key somewhere weaker.
3. **Forget** is durable: the key is deleted, the session closed, and the device refused from then on.
4. **Deadlines**: a request past its deadline never reaches a handler; neither does an expired durable message.
5. **Durable delivery**: streams, numbers, the high mark kept on disk before an ACK, resends dropped by number; the
   handler gets the message's id for its own side effects, which only it can make idempotent.
6. **Bounds**: queued records, handshakes in progress, requests being handled (8 a session) and unsent output
   (256 KB) are limited.

## 8. Versions and compatibility

Link 1.x promises: the baseline (pairing, IK sessions, HELLO, MSG, REQ/RSP, ERR, PING) works between any 1.x device
and 1.x host app. Everything else is a feature named in HELLO's `features` and used only when both sides name it.
Unknown frame types, unknown JSON fields and the reserved byte are ignored, never fatal, outside the handshakes. Each
app's own messages have their own version (`v`), separate from Link's. A security fix MAY raise the minimum version;
the device then tells the user which host app to update.

## 9. Conformance

The firmware under a hostile host: `figos-host link-test` (`tools/host/src/link_test.c`, in `make test`) feeds raw frames
to the device's own code: answers from the wrong app, id or session, timeouts out of range and long ones honoured, an
app's storage failure and its refusal of a durable message, a grant revoked in the middle of a transfer, a host's other
message version, the logs without the user's approval, malformed frames.

`figos link test check` (the firmware's own code as a fake device, `tools/link/figlink.c`) checks a host app: a session
and HELLO, PING, an unknown path refused, an app the device didn't grant refused, a request with no time left not handled,
a tampered record closing the session, a frame before HELLO closing it, an unknown device refused without an answer, an
unknown version given no session. `vectors/` has the published Noise vectors for the three patterns (cacophony),
Link's own pairing and session transcripts from fixed keys, frame encodings, refusals and a Rekey, and (`durable.json`)
durable frames, file chunks, ACKs and a receiver's run (what it delivers and acks for a sequence of frames).
