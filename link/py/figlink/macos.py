# macOS helpers for hosts that need a permission (link/README.md, "Packaging a host on macOS"): which app macOS asks in
# the name of, and System Settings opened at the exact pane, so the device can say "switch on Terminal" and offer
# "Open on Mac". Opening System Settings needs no permission itself.
from __future__ import annotations

import asyncio
import os
import re
import subprocess
import sys

PANES = {
    "accessibility": "Privacy_Accessibility",
    "automation": "Privacy_Automation",
    "localNetwork": "Privacy_LocalNetwork",
    "screenRecording": "Privacy_ScreenCapture",
}


async def open_mac_settings(pane: str) -> None:
    """Opens System Settings › Privacy & Security at that pane ("accessibility", "automation", "localNetwork",
    "screenRecording"), on this Mac."""
    if sys.platform != "darwin":
        raise RuntimeError("System Settings is macOS only")
    if pane not in PANES:
        raise ValueError(f"pane: one of {', '.join(PANES)}")
    p = await asyncio.create_subprocess_exec("/usr/bin/open", f"x-apple.systempreferences:com.apple.preference.security?{PANES[pane]}",
                                             stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if await p.wait() != 0:
        raise RuntimeError(f"open exited {p.returncode}")


def responsible_app() -> str:
    """The app macOS asks permissions in the name of: the first app bundle among this process's ancestors ("Terminal",
    "iTerm", "Visual Studio Code"), or "python" when there's none (a LaunchAgent)."""
    if sys.platform != "darwin":
        return ""
    pid = os.getpid()
    for _ in range(16):
        if pid <= 1:
            break
        r = subprocess.run(["/bin/ps", "-o", "ppid=,comm=", "-p", str(pid)], capture_output=True, text=True)
        m = re.match(r"^(\d+)\s+(.*)$", r.stdout.strip())
        if not m:
            break
        app = re.search(r"/([^/]+)\.app/Contents/MacOS/", m.group(2))
        if app and app.group(1) != "Python":    # the interpreter itself runs from Python.app: not who macOS asks for
            return app.group(1)
        pid = int(m.group(1))
    return "python"
