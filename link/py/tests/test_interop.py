# The firmware's own Link code (tools/link/figlink, a fake device built from components/figos/link) against this
# library over TCP, as link/js/test/interop.test.ts runs it: pairing with the same code on both sides, the conformance
# checks (SPEC §9), a script of traffic (link/examples/hello/hello.figlink).
import asyncio
import os
import re
import shutil
import subprocess
import tempfile
import unittest

from device import LINK
from figlink import Errors, Host, LinkError

TOOLS = os.path.join(os.path.dirname(LINK), "tools", "link")
WIN = os.name == "nt"
EXE = ".exe" if WIN else ""
FIGLINK = os.path.join(TOOLS, "build", "figlink" + EXE)
MSYS2 = os.environ.get("MSYS2_ROOT") or r"C:\msys64"
# Windows: MSYS2's clang64 and usr/bin on PATH, to build figlink and to run it (its sanitizers' runtime DLLs are there)
TOOL_ENV = ({**os.environ, "MSYSTEM": "CLANG64", "PATH": os.pathsep.join(
    [os.path.join(MSYS2, "clang64", "bin"), os.path.join(MSYS2, "usr", "bin"), os.environ.get("PATH", "")])} if WIN else None)


def build() -> str | None:
    """Builds figlink; the reason it can't when it can't (no compiler, no make). Windows: in MSYS2's clang64."""
    env = TOOL_ENV
    path = env["PATH"] if env else None
    if not shutil.which("make", path=path) or not (shutil.which("cc", path=path) or shutil.which("clang", path=path)):
        return "no make or C compiler"
    r = subprocess.run(["make", "-s", "-C", TOOLS.replace("\\", "/"), "build/figlink" + EXE], capture_output=True, text=True,
                       env=env, executable=shutil.which("make", path=path))
    return None if r.returncode == 0 and os.path.exists(FIGLINK) else f"figlink doesn't build: {r.stderr[-400:]}"


async def run(*args) -> tuple[int, str]:
    # the host runs in this process: the fake device must run beside it, never blocking it
    p = await asyncio.create_subprocess_exec(FIGLINK, *args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=TOOL_ENV)
    out, _ = await p.communicate()
    return p.returncode, out.decode()


class Interop(unittest.IsolatedAsyncioTestCase):
    async def test_c_device_pair_check_run(self):
        why = build()
        if why:
            self.skipTest(why)
        state = tempfile.mkdtemp(prefix="figlink-state-")
        host = await Host.open(app_id="test.interop", name="Interop host", key_store="file",
                               data_dir=tempfile.mkdtemp(prefix="figlink-host-"), advertise=False)
        self.addAsyncCleanup(host.close)

        def on_request(r):
            if r.path == "ping":
                return {"pong": 1}
            raise LinkError(Errors.UNKNOWN_PATH)
        durable = []

        def on_message(m):
            if m.durable:
                durable.append((f"{len(m.body)} {m.meta.decode()}" if m.file else m.body.decode(), m.msg_id))
        host.serve("hello", caps=["hello.ping"], on_request=on_request, on_message=on_message,
                   on_connect=lambda w: host.send(w.id, "hello", "time", "now"))
        await host.start()
        # --port 0: the device binds a port the system picks and prints it in its "pairing mode on port N" line
        dev = await asyncio.create_subprocess_exec(FIGLINK, "pair", "--port", "0", "--state", state,
                                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=TOOL_ENV)
        out = ""
        reading = None
        try:
            async def pump():
                nonlocal out
                while True:
                    line = await dev.stdout.readline()
                    if not line:
                        return
                    out += line.decode()
            reading = asyncio.ensure_future(pump())
            port = None
            for _ in range(200):
                m = re.search(r"pairing mode on port (\d+)", out)
                if m:
                    port = int(m.group(1))
                    break
                if dev.returncode is not None or reading.done():
                    self.fail(f"the device exited before pairing mode (exit {dev.returncode}): {out}")
                await asyncio.sleep(0.05)
            self.assertIsNotNone(port, f"the device never reached pairing mode: {out}")

            # the user compares the two codes: here, the device's printed code with the one the host shows
            async def on_code(code, device):
                for _ in range(200):
                    if re.search(r"code \d{3} \d{3}", out):
                        break
                    await asyncio.sleep(0.05)
                m = re.search(r"code (\d{3} \d{3})", out)
                return bool(m) and m.group(1) == code
            info = await host.pair(address=f"127.0.0.1:{port}", on_code=on_code)
            await asyncio.wait_for(dev.wait(), 30)
            await reading
        finally:
            if dev.returncode is None:
                dev.kill()
                await dev.wait()
            if reading and not reading.done():
                reading.cancel()
        self.assertRegex(out, r"ok {3}paired with Interop host")
        self.assertEqual(info.granted, ["hello"])
        code, check = await run("check", "--state", state, "--app", "hello")
        self.assertIn("every check passes", check, check)
        code, script = await run("run", os.path.join(LINK, "examples", "hello", "hello.figlink"), "--state", state)
        self.assertIn("script passes", script, script)
        # durable messages from the firmware's own queue and store: each once, in order, across a drop and a reboot
        code, dur = await run("run", os.path.join(LINK, "examples", "hello", "durable.figlink"), "--state", state)
        self.assertIn("script passes", dur, dur)
        self.assertEqual([b for b, _ in durable], ['{"text":"one"}', '{"text":"two"}', '{"text":"after a drop"}',
                                                    '{"text":"after a reboot"}', '9000 {"ms":1200}'])
        self.assertEqual(len({i for _, i in durable}), 5)
        # and this host's queue to the device
        host.queue(host.devices()[0].id, "hello", "note/saved", {"id": "n1"})
        sc = os.path.join(state, "back.figlink")
        with open(sc, "w") as f:
            f.write("expect-durable hello note/saved within 5\n")
        code, back = await run("run", sc, "--state", state)
        self.assertIn('durable hello note/saved: {"id":"n1"}', back, back)
        for _ in range(40):
            if not host.outbox():
                break
            await asyncio.sleep(0.05)
        self.assertEqual(host.outbox(), [])
        if os.environ.get("FIGLINK_VERBOSE"):
            print(check, script)


if __name__ == "__main__":
    unittest.main()
