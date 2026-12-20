# SPDX-License-Identifier: MIT
"""The figOS firmware for the CMF Watch Pro 2 from what ./build compiled: the image S.pkg, then the stock JX402
1.0.0.73 app.bin patched with the figOS stub, figOS's fonts on NOR and S.pkg in res_e, then the stock OTA image.
Runs in cmf-watch-sdk's environment (uv run --project cmf-watch-sdk), whose wp2apps does the patching."""

import sys
import tempfile
from pathlib import Path

from wp2apps import firmware, package, paths
from wp2apps.cli import ota_image

HERE = Path(__file__).resolve().parent
OUT = HERE / "target"
ELF = "thumbv7em-none-eabi/release"
# shell/build.rs FONTS_AT: NOR after app.bin and its stub, read in place by S.pkg
FONTS_AT = 0x1027_0000
# About shows "1.0.0.73-figos"
LABEL = "figos"


def main() -> None:
    elf = (HERE / "shell/target" / ELF / "figos-shell").read_bytes()
    image = (OUT / "figos.bin").read_bytes()
    relocs = package.relocations(elf)
    shell = package.pack(image, name="figOS", version=2, kind=package.KIND_SHELL,
                         entry=package.check_elf(image, elf), relocs=relocs, abi_minor=0)
    (OUT / "S.pkg").write_bytes(shell)
    print(f"S.pkg: {len(shell)} bytes, image {len(image)}, {len(relocs)} relocations")
    # res_e (/NAND:E, the Exercise videos on stock) carries S.pkg; the stub installs it from there after a flash
    res_e = firmware.sdfs({"S.pkg": shell})
    app = firmware.patch(paths.stock_app(), (OUT / "wp2-stub.bin").read_bytes(), label=LABEL, quiet_hog=True,
                         blob=(FONTS_AT, (OUT / "figos-fonts.bin").read_bytes()),
                         res_e_version=firmware.res_e_version(res_e))
    (OUT / "app-wp2.bin").write_bytes(app)
    print(f"app-wp2.bin: {len(app)} bytes")
    if "--ota" in sys.argv:
        with tempfile.TemporaryDirectory() as tmp:
            fw = ota_image(paths.firmware(), app, Path(tmp), res_e=res_e)
            (OUT / "fw-wp2.bin").write_bytes(fw.read_bytes())
        print(OUT / "fw-wp2.bin")


if __name__ == "__main__":
    main()
