# SPDX-License-Identifier: MIT
"""The figOS firmware for the CMF Watch Pro 2 from what ./build compiled: the image S.pkg, then the stock JX402
1.0.0.73 app.bin patched with the figOS stub, figOS's fonts on NOR and S.pkg in res_e, then the stock OTA image.
Runs in cmf-watch-sdk's environment (uv run --project cmf-watch-sdk), whose wp2apps does the patching."""

import argparse
import re
import struct
import sys
import tempfile
from pathlib import Path

from wp2apps import firmware, package, paths
from wp2apps.cli import ota_image

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from phone_apps import patches  # noqa: E402

OUT = HERE / "target"
ELF = "thumbv7em-none-eabi/release"
# shell/build.rs FONTS_AT: NOR after app.bin and its stub, read in place by S.pkg
FONTS_AT = 0x1027_0000
# About shows "1.0.0.73-figos"
LABEL = "figos"
# msgbox 267 ("Paired") closing (ev 26/27) enters the stock clock: over figOS's view 16 that rebuilds the view cache
# and leaves no view at all; without the call the popup closes onto what was under it
PAIRED_CLOSE_CLOCK, CLOCK_ENTER = 0x100680C4, 0x1005DAAC
# the notification parser storing a message: through the stub's message(), which keeps the app's bundle id with it
MESSAGE_CALL, MESSAGE_STORE = 0x10052B18, 0x100C45A4
# the same parser drops a notification with no title: its record {type, 0, u32 time, u8 title length, title, text} counts
# 6 bytes until a title comes, and 6 or fewer are thrown away. The length is 0 (over a debug print) and counted from the
# start, a title still goes in its place; figOS writes the app's name for a missing one (board.c post)
NO_TITLE = (
    (0x10052D4E, "039b9a48227818439a49f9f05efd", "0023a371" + "00bf" * 5),  # movs r3, #0; strb r3, [r4, #6]; nop
    (0x10052D70, "0623", "0723"),  # movs r3, #6 -> #7
)
# a daily goal met (steps, calories, the third goal, stand hours): the goal check 0x100C9BD4 opens GOAL_COMPLETE
# (msgbox 0x103) with `bl 0x101B9EEE` (msgbox_cache_popup); without the call figOS shows it (board.c goal_note)
GOAL_POPUPS, MSGBOX_POPUP = (0x100C9C20, 0x100C9C4A, 0x100C9C78, 0x100C9CAA), 0x101B9EEE
# the battery's low-level events in the launcher's message handler: event 5 opens POWER_SAVING (msgbox 0xFE), event 6
# LOW_POWER (0xFD, "less than 20 %"), each with `bl 0x101B9EEE`; without the call the stock shows nothing over figOS
BATTERY_POPUPS = (0x1005E2CE, 0x1005E2EC)
# figOS's transitions (stub/src/fx.rs): the view manager's one post to the composer, and the display engine driver's
# compose, a word of its API
POST_CALL, STOCK_POST = 0x1018D0BE, 0x1010184C
DE_COMPOSE, STOCK_DE_COMPOSE = 0x101F6DC0, 0x2FFB35BD
# the stub's version Companion reads (wp2-core layout.rs STUB_VERSION): the OTA's version code by default
STUB_VERSION = int(re.search(r"pub const STUB_VERSION: u32 = (\d+);",
                             (HERE / "cmf-watch-sdk/fw/wp2-core/src/layout.rs").read_text())[1])


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ota", action="store_true", help="also target/fw-wp2.bin, the stock OTA image")
    ap.add_argument("--version-code", type=lambda v: int(v, 0), default=0x10000 + STUB_VERSION, metavar="N",
                    help="with --ota: ota.xml version_code (default 0x10000 + STUB_VERSION)")
    args = ap.parse_args()
    elf = (HERE / "shell/target" / ELF / "figos-shell").read_bytes()
    image = (OUT / "figos.bin").read_bytes()
    relocs = package.relocations(elf)
    shell = package.pack(image, name="figOS", version=2, kind=package.KIND_SHELL,
                         entry=package.check_elf(image, elf), relocs=relocs, abi_minor=0)
    (OUT / "S.pkg").write_bytes(shell)
    print(f"S.pkg: {len(shell)} bytes, image {len(image)}, {len(relocs)} relocations")
    # res_e (/NAND:E, the Exercise videos on stock) carries S.pkg; the stub installs it from there after a flash
    res_e = firmware.sdfs({"S.pkg": shell})
    stub = (OUT / "wp2-stub.bin").read_bytes()
    app = firmware.patch(paths.stock_app(), stub, label=LABEL, quiet_hog=True, no_message_popup=True,
                         blob=(FONTS_AT, (OUT / "figos-fonts.bin").read_bytes()),
                         res_e_version=firmware.res_e_version(res_e))
    app = bytearray(app)
    firmware.put(app, PAIRED_CLOSE_CLOCK, firmware.thumb_bl(PAIRED_CLOSE_CLOCK, CLOCK_ENTER), firmware.NOP_W)
    for at in GOAL_POPUPS + BATTERY_POPUPS:
        firmware.put(app, at, firmware.thumb_bl(at, MSGBOX_POPUP), firmware.NOP_W)
    hooks = struct.unpack_from("<3I", stub, firmware.STUB_HEADER_V11.size)
    if any(not h & 1 or not 0 <= h - firmware.APP_VBASE - firmware.STUB_OFFSET < len(stub) for h in hooks):
        raise ValueError("bad figOS stub header: message, post, de")
    message, post, de = hooks
    for at, old, new in ((MESSAGE_CALL, MESSAGE_STORE, message), (POST_CALL, STOCK_POST, post)):
        firmware.put(app, at, firmware.thumb_bl(at, old), firmware.thumb_bl(at, new & ~1))
    firmware.put(app, DE_COMPOSE, struct.pack("<I", STOCK_DE_COMPOSE), struct.pack("<I", de))
    for at, old, new in NO_TITLE:
        firmware.put(app, at, bytes.fromhex(old), bytes.fromhex(new))
    # the bundle ids the notification parser knows: some places given to other apps (../phone_apps.py BUNDLES)
    for old, new in patches():
        if app.count(old) != 1 or len(old) != len(new):
            raise ValueError(f"{old!r}: {app.count(old)} times in app.bin, not once")
        at = app.index(old)
        app[at:at + len(old)] = new
    firmware.fix_acth(app)
    firmware.check_acth(app)
    (OUT / "app-wp2.bin").write_bytes(app)
    print(f"app-wp2.bin: {len(app)} bytes")
    if args.ota:
        with tempfile.TemporaryDirectory() as tmp:
            fw = ota_image(paths.firmware(), app, Path(tmp), args.version_code, res_e=res_e)
            (OUT / "fw-wp2.bin").write_bytes(fw.read_bytes())
        print(f"{OUT / 'fw-wp2.bin'} (version code {args.version_code:#x})")


if __name__ == "__main__":
    main()
