# DNS-SD for Link (link/SPEC.md §6): a host advertises _figlink._tcp; a device in pairing mode advertises
# _figlink-pair._tcp. On macOS through mDNSResponder's dns-sd tool (no multicast socket of our own); elsewhere through
# Avahi's tools when they're installed; otherwise nothing is advertised and the device's cached or typed address is
# used. The same approach as link/js/src/mdns.ts.
from __future__ import annotations

import asyncio
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass, field


@dataclass
class Found:
    instance: str
    host: str
    port: int
    address: str
    txt: dict = field(default_factory=dict)


class Advertisement:
    def __init__(self, proc: subprocess.Popen):
        self._p = proc
        self._stopped = False

    def stop(self) -> None:
        if self._stopped:
            return
        self._stopped = True
        try:
            self._p.stdin.close()             # the shell below ends dns-sd when its stdin closes
        except OSError:
            pass


def advertise(instance: str, type_: str, port: int, txt: dict) -> Advertisement | None:
    kv = [f"{k}={v}" for k, v in txt.items()]
    if sys.platform == "darwin":
        argv = ["/usr/bin/dns-sd", "-R", instance, type_, "local", str(port), *kv]
    elif shutil.which("avahi-publish"):
        argv = ["avahi-publish", "-s", instance, type_, str(port), *kv]
    else:
        return None
    # through a shell that ends it when our stdin closes: the registration goes with this process, however it ends
    # (a dns-sd left behind would keep advertising a port nobody listens on)
    try:
        p = subprocess.Popen(["/bin/sh", "-c", '"$@" & c=$!; read _; kill $c', "sh", *argv],
                             stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except OSError:
        return None
    return Advertisement(p)


async def _run(cmd: str, args: list[str], secs: float, until=None) -> str:
    # dns-sd buffers its output into a pipe until it exits: give it a terminal (script), so lines come as they happen
    argv = ["/usr/bin/script", "-q", "/dev/null", cmd, *args] if sys.platform == "darwin" else [cmd, *args]
    try:
        p = await asyncio.create_subprocess_exec(*argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                                 stderr=subprocess.DEVNULL)
    except OSError:
        return ""
    out = ""
    loop = asyncio.get_running_loop()
    end = loop.time() + secs
    try:
        while True:
            left = end - loop.time()
            if left <= 0:
                break
            try:
                chunk = await asyncio.wait_for(p.stdout.read(4096), left)
            except asyncio.TimeoutError:
                break
            if not chunk:
                break
            out += chunk.decode(errors="replace")
            if until and until(out):
                break
    finally:
        if p.returncode is None:
            try:
                p.kill()
            except ProcessLookupError:
                pass
        await p.wait()
    return out


async def browse(type_: str, secs: float = 2.5) -> list[Found]:
    """Instances of type_ on the LAN, resolved (macOS only for now)."""
    if sys.platform != "darwin":
        return []
    b = await _run("/usr/bin/dns-sd", ["-B", type_, "local"], secs)
    names: list[str] = []
    for line in b.replace("\r", "").split("\n"):
        m = re.search(r"\s+Add\s+\d+\s+\d+\s+\S+\s+\S+\s+(.+)$", line)
        if m and m.group(1).strip() not in names:
            names.append(m.group(1).strip())
    found: list[Found] = []
    for inst in names:
        l = (await _run("/usr/bin/dns-sd", ["-L", inst, type_, "local"], 2.0,
                        lambda o: re.search(r"can be reached at .*\n.*\S", o.replace("\r", "")) is not None)).replace("\r", "")
        m = re.search(r"can be reached at (\S+?)\.?:(\d+)", l)
        if not m:
            continue
        after = (l[l.index(m.group(0)) + len(m.group(0)):].split("\n") + [""])[1]
        txt = {}
        for kv in after.strip().split():
            i = kv.find("=")
            if i > 0:
                txt[kv[:i]] = kv[i + 1:]
        host = m.group(1)
        g = await _run("/usr/bin/dns-sd", ["-G", "v4", host], 2.0,
                       lambda o: re.search(r"\d+\.\d+\.\d+\.\d+", "\n".join(o.split("\n")[1:])) is not None)
        a = re.search(r"(\d+\.\d+\.\d+\.\d+)", "\n".join(g.split("\n")[1:]))
        found.append(Found(inst, host, int(m.group(2)), a.group(1) if a else host, txt))
    return found
