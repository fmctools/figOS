# The smallest figOS Link host, in Python: it serves the device app "hello", answers "ping" and pushes the time
# (link/examples/hello/hello.ts, the same host).
#   python3 hello.py pair [HOST:PORT]   pair with a device in pairing mode (Settings › Connected devices › Pair)
#   python3 hello.py                    serve the devices it paired with (runs in the foreground until Ctrl-C)
#   python3 hello.py forget             forget every device it paired with
import asyncio
import os
import sys
import time
from datetime import datetime, timezone

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))     # this repository's figlink
from figlink import Errors, Host, LinkError  # noqa: E402


def now() -> dict:
    return {"now": datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")}


async def main(cmd: str | None, address: str | None) -> None:
    host = await Host.open(app_id="dev.figos.example.hello", name="Hello host", log=lambda l: print(f"[link] {l}"))

    def on_request(r):
        if r.path == "ping":
            return {"pong": int(time.time() * 1000)}
        raise LinkError(Errors.UNKNOWN_PATH, f"no {r.path}")

    host.serve("hello", caps=["hello.ping", "hello.time"], on_request=on_request,
               on_message=lambda m: print(f"{m.device.name} says {m.path}: {m.text()}"),
               on_connect=lambda w: host.send(w.id, "hello", "time", now()))
    await host.start()

    if cmd == "pair":
        async def on_code(code, device):
            # the code goes where the user sees it; only their yes confirms (input() runs off the event loop)
            a = await asyncio.to_thread(input, f"{device.name} (key {device.fingerprint}) shows {code}? "
                                               "Same code on the device? [y/N] ")
            return a.strip().lower() == "y"
        w = await host.pair(on_code=on_code, address=address)
        print(f"paired with {w.name}; it let this host reach: {', '.join(w.granted) or 'nothing yet'}")
    elif cmd == "forget":
        for w in host.devices():
            await host.forget_device(w.id)
        print("forgot every device")
        await host.close()
        return

    print(f'serving "hello" on port {host.port} for {", ".join(w.name for w in host.devices()) or "no device yet"}')
    try:
        while True:
            await asyncio.sleep(10)
            for w in host.devices():
                if w.connected:
                    host.send(w.id, "hello", "time", now())
    finally:
        await host.close()


if __name__ == "__main__":
    try:
        asyncio.run(main(sys.argv[1] if len(sys.argv) > 1 else None, sys.argv[2] if len(sys.argv) > 2 else None))
    except KeyboardInterrupt:
        pass
