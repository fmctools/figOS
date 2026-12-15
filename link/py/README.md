# figlink: figOS Link for Python

The Python reference library for figOS Link hosts (`link/SPEC.md`): pair with a figOS device, accept its sessions,
serve its apps, send and request, and take and send durable messages and files (§5.8). It is the second independent
implementation beside `link/js`, checked against the same vectors and against the firmware's
own Link code. Pure standard library, asyncio, Python 3.11 or later; nothing to install.

| Piece | File |
| --- | --- |
| X25519, ChaCha20-Poly1305, SHA-256 / HMAC / Noise's HKDF | `figlink/crypto.py` |
| Noise XX, IK, XXpsk3 (revision 34) | `figlink/noise.py` |
| Frames, payloads, preambles, pairing values, the channel with Rekey | `figlink/proto.py` |
| Records over asyncio streams | `figlink/records.py` |
| The key: the Keychain (`/usr/bin/security`) or a 0600 file | `figlink/keystore.py` |
| DNS-SD through `dns-sd` | `figlink/mdns.py` |
| System Settings at a pane, the app macOS asks in the name of | `figlink/macos.py` |
| Durable state (`durable.json`) and the receiver's rules | `figlink/durable.py` |
| The host | `figlink/host.py` |

## A host in a page

```python
import asyncio
from figlink import Host, LinkError, Errors      # in this repository: sys.path.insert(0, "link/py")

async def main():
    host = await Host.open(app_id="dev.example.notes", name="Notes host")      # its key: the Keychain, made once

    async def on_request(r):                       # r.path, r.body, r.json(), r.msg_id, r.deadline (time.monotonic())
        if r.path == "list":
            return {"titles": await titles()}      # bytes, a string, or an object sent as JSON
        raise LinkError(Errors.UNKNOWN_PATH)       # a status the figOS app gets as FIG_ERR_*

    host.serve("notes", caps=["notes.apple"], on_request=on_request,
               on_message=lambda m: add_note(m.text(), m.msg_id),          # msg_id: your idempotency key
               on_connect=lambda w: host.send(w.id, "notes", "hello", "{}"))
    await host.start()                             # listens, advertises _figlink._tcp

    async def on_code(code, device):               # your UI; only True confirms
        return await ask_user(f"Does {device.name} show {code}?")
    await host.pair(on_code=on_code)               # the device: Settings › Connected devices › Pair
    await asyncio.Event().wait()

asyncio.run(main())
```

`await host.request(device_id, app, path, body, timeout_ms=5000)` asks the figOS app something (a `Reply` with
`status` and `body`; `LinkError(TIMEOUT)` means the outcome is unknown); `host.send(device_id, app, path, body)` is a
live message (`LinkError(OFFLINE)` when the device isn't connected); `host.devices()`, `host.connected(id)`,
`await host.forget_device(id)` (durable: the device is refused from then on), `await host.close()`. Handlers may be
plain functions or coroutines. A handler that blocks (`input()`) blocks every session: run it with
`asyncio.to_thread`, as `examples/hello.py` does.

What the library does so you don't get it wrong: `pair()` waits for `on_code` to return `True` (anything else is a
no); the key is per installation in the Keychain (a 0600 file only with `key_store="file"`, or your own object with
`load`, `save`, `remove` and `kind`) and a failing store raises rather than writing it somewhere weaker; requests past
their deadline never reach your handler; sessions, handshakes, records, requests (8 at once), durable frames waiting
and unsent output (256 KB) are bounded. The data dir is the JS library's (`~/Library/Application Support/figos-link/
<app_id>` on macOS, `~/.config/figos-link/<app_id>` elsewhere), with the same `devices.json` and `durable.json`.

Linux has no default key store, so `Host.open` raises `KeyStoreError` there unless you pass `key_store="file"` or your
own object. `examples/hello.py` doesn't pass it, so add `key_store="file"` to its `Host.open` call before you run it on
Linux.

## Durable messages and files

When the device names `"durable"` in HELLO (the library always does), what a figOS app queued while this computer
slept arrives at `on_message` once its session is up, in order, at least once, with resends dropped by the library:

```python
async def on_message(m):
    if m.durable:                                  # m.kind "queue" or "latest"; m.deadline: None (never) or time.monotonic()
        if m.file:                                 # a file sent in chunks: m.body is all of it, m.meta its description
            save(m.meta, m.body)
        else:
            await add_note(m.text(), key=m.msg_id) # the same msg_id for every resend: make the effect idempotent
    # returning acknowledges it (the high mark is on disk first);
    # raise LinkError(Errors.UNKNOWN_PATH) (or any code) to refuse it for good;
    # raise LinkError(Errors.BUSY) to leave it for later: no ACK, the session closes, the device sends it again.
    # Any other exception refuses it as REMOTE.

host.serve("notes", on_message=on_message, max_file_bytes=512 * 1024)   # bigger files: TOO_BIG
```

One durable message is handled at a time per device and app; an expired one never reaches the handler.

The other way, `host.queue()` keeps a message on disk until the device acknowledges it and sends it whenever the device
is connected:

```python
msg_id = host.queue(device_id, "notes", "note/add", {"text": "Buy milk"})              # QUEUE: never expires
host.queue(device_id, "notes", "status", {"n": 2}, latest=True, ttl_ms=600_000)         # LATEST: replaces a pending one
host.outbox(device_id)                             # [Queued(device, app, path, msg_id, kind, deadline)]
host.on("acked", lambda o: print(o.msg_id, o.status))     # 0, the device's refusal code, or DENIED if dropped unsent
host.on("expired", lambda o: print(o.msg_id, o.unknown))  # unknown: it had been sent, so the device may have it
```

(`serve(..., on_acked=, on_expired=)` get the same `Outcome` per app.) Each device and app has its own stream (a random
32-bit id) and numbers that are never reused, kept across restarts; at most 8 messages or 64 KB go unacknowledged at
a time; an ACK acknowledges everything before it. Forgetting the device, pairing it again or the device revoking the
app drops what was queued for it.

## Testing

```bash
cd link/py && ./run-tests.sh          # or: make test, or: python3 -m unittest discover -s tests -v
```

| Test | What |
| --- | --- |
| `test_crypto.py` | X25519 (RFC 7748 §5.2, the 1,000 iterations, §6.1; zero results refused) and ChaCha20, Poly1305, the AEAD (RFC 8439) |
| `test_noise.py` | `vectors/noise/cacophony.json`: IK, XX, XXpsk3 |
| `test_vectors.py` | `vectors/pairing.json`, `session.json`, `frames.json` byte for byte (the steps of `js/test/gen-vectors.ts`, with `tests/device.py` as the device) |
| `test_durable_rules.py` | durable frames and file chunks, the receiver's rules one by one, and `vectors/durable.json` (skipped when it isn't there) |
| `test_loopback.py`, `test_durable.py` | the Host against the Python device over TCP: pairing, HELLO, requests both ways, refusals, forget; durable both ways (dedupe across a dropped session and a restart, expiry, busy, files, too big, LATEST, TTL, the window, resends) |
| `test_interop.py` | the firmware's own Link code: builds `tools/link/build/figlink`, pairs with it (the printed code compared), then `figlink check` and `figlink run examples/hello/hello.figlink` |
| `test_keystore.py` | the 0600 file store; a failing store stops the host |

The tests use `key_store="file"` and temporary dirs; nothing touches the Keychain. The pure crypto is what they run;
`FIGLINK_CRYPTO=native` uses the `cryptography` package instead when it is installed (faster for big files).

`examples/hello.py` is `link/examples/hello/hello.ts` in Python: `python3 examples/hello.py pair`, then
`python3 examples/hello.py`; `bin/figos link test pair` gives a device to pair it with.
