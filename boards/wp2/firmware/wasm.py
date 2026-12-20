"""Installed apps (WebAssembly, design/os/installable-apps.md) on a CMF Watch Pro 2 running figOS, over Bluetooth.

The lines are figOS's console's `app` command (components/figos/sys/wasm_apps.c), one host message (MSG) each; figOS's
answers ("@OK", "@ERR", "@APP" lines) come back as EVENTs (boards/wp2 board.c link_poll, syscalls.c _write).

  uv run --project boards/wp2/firmware/cmf-watch-sdk python boards/wp2/firmware/wasm.py \\
      [--address ADDR | --hci-port N] install APP.wasm [--version N] | remove ID | list | console LINE

`--version` is the store's build number (major << 20 | minor << 10 | patch), kept with the app and shown by `list` as
`v<N>`; without it, 0.
"""
import argparse
import asyncio
import base64
import sys
import zlib
from pathlib import Path

from wp2apps import channel
from wp2apps import cli as wp2

LINE = channel.MSG_MAX


async def answers(s, until, timeout: float) -> str:
    """figOS's "@" lines until one that `until` accepts (returned); "@ERR" ends it too."""
    async with asyncio.timeout(timeout):
        while True:
            line = (channel.text((await channel.recv(s)).data) or "").strip()
            if until(line):
                return line
            if line.startswith("@ERR"):
                raise RuntimeError(line)


async def install(s, data: bytes, version: int = 0) -> str:
    await channel.send(s, f"app begin {len(data)} {zlib.crc32(data):08x} {version}".encode())
    await answers(s, lambda l: l.startswith("@OK app begin"), 20)
    lines, off = [], 0
    while off < len(data):
        head = f"app data {off} "
        n = (LINE - len(head)) // 4 * 3                 # base64: 4 characters for 3 bytes
        lines.append((head + base64.b64encode(data[off:off + n]).decode()).encode())
        off += n
    await channel.Pipe(s).send(lines, wait=30)
    # the "@OK app data" answers went out as they came (or were dropped with the outbox full): the end says if all came
    await channel.send(s, b"app end")
    await answers(s, lambda l: l.startswith("@OK app end"), 20)
    return await answers(s, lambda l: l.startswith("@APP installed") or l.startswith("@APP not installed"), 60)


async def remove(s, app_id: str) -> str:
    await channel.send(s, f"app remove {app_id}".encode())
    return await answers(s, lambda l: l.startswith("@APP removed") or l.startswith("@APP not removed"), 30)


async def listing(s) -> str:
    await channel.send(s, b"app list")
    out = []
    await answers(s, lambda l: (out.append(l), l.endswith(" installed") and l.startswith("@APP "))[1], 30)
    return "\n".join(out[1:])                           # (the first is "@OK app list")


async def console(s, line: str) -> str:
    """Any line of figOS's console (sramtest, fps, …): its "@" answers until 5 s pass without one (40 s for the first)."""
    await channel.send(s, line.encode())
    out, wait = [], 40
    while True:
        try:
            msg = await channel.recv(s, timeout=wait)
        except TimeoutError:
            break
        text = (channel.text(msg.data) or "").strip()
        if text:
            out.append(text)
            wait = 5
    if not out:
        raise RuntimeError("no answer")
    return "\n".join(out)


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--address")
    p.add_argument("--hci-port", type=int)
    sub = p.add_subparsers(dest="cmd", required=True)
    i = sub.add_parser("install")
    i.add_argument("wasm", type=Path)
    i.add_argument("--version", type=int, default=0, help="the store's build number (u32), shown by list as v<N>")
    sub.add_parser("remove").add_argument("id")
    sub.add_parser("list")
    sub.add_parser("console").add_argument("line", help='a console line, e.g. "sramtest" or "fps"')
    a = p.parse_args()
    if (a.address is None) == (a.hci_port is None):
        p.error("give --address (a watch) or --hci-port (the emulator)")
    if a.cmd == "install" and not 0 <= a.version < 1 << 32:
        p.error("--version is a u32")
    act = {"install": lambda s: install(s, a.wasm.read_bytes(), a.version), "remove": lambda s: remove(s, a.id),
           "list": listing, "console": lambda s: console(s, a.line)}[a.cmd]
    try:
        print(asyncio.run(wp2.with_watch(a, act, resume=True)))
    except (RuntimeError, channel.NoApp, TimeoutError) as e:
        print(f"error: {e or type(e).__name__}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
