# Device capture: what a picture from the board is

`bin/figos dev --target board` and the MCP tools (`screenshot`, `film`, `sweep`, `compare` with `target: board`) drive the
real device with the simulator's verbs. Pictures come over the USB console as PNGs in the simulator's form: RGB565
expanded the same way, through the same disc (`tools/host/src/png.c`), so a board shot compares with a golden.

## None of these is the glass

| Picture | How it's made | What it catches | What it can't |
| --- | --- | --- | --- |
| `shot` (default, `panel`) | the shadow: every pixel the sender put on the wire, stored where it landed (`panel on`, 434 KB of PSRAM, a copy per band) | damage and retained-frame bugs: stale pixels, wrong clips, bad bands, dither. No frame is drawn for it | anything after the wire: a corrupted transfer, what the CO5300 does with its memory, tearing, brightness, the optics |
| `shot fb` | a whole frame drawn for the shot (`gfx_want_snap` turns off retained and skipped frames for it) | what the OS would draw now | it replaces the frames it should inspect: a bug in a retained frame vanishes, and the real frame after it repairs the panel. This is how the slider's bugs were missed |
| `film` (burst) | the shadow copied after each send, kept on the board, read afterwards | what changes frame to frame, with the board's times | the same as `shot`; it costs each copy on the sender, so timing shifts a little |
| `stale` | `shot` then `shot fb`, exactly compared (both carry the send's dither) | pixels the panel kept and a fresh frame wouldn't have | only meaningful on a still screen; the second shot repairs the panel |

So: a board shot proves what the firmware sent. It doesn't prove what the glass showed. When a person sees something a shot
doesn't, believe the person, and photograph the glass.

The shadow costs PSRAM and sender time, so it's off until a tool asks and is never kept across a restart. Timing runs
(`perf`, `power`) should use `panel off`.

## Reading the panel's own memory

The CO5300 datasheet (V0.01) lists instruction 03h as "Command / pixel read", on one wire (SIO0), with Memory Start Read
(2Eh) and Memory Continuous Read (3Eh), and first and continuous checksums (AAh, AFh) over the registers and the frame
memory. None of it has been tried on this board. To find out:

1. `core/qspi_io.c`'s `rx_param` returns not-supported today; it would need a half-duplex read on SIO0, between frames.
2. Read a small window with 03h + 2Eh after setting CASET/RASET, and compare it with the shadow. Unknowns: the dummy
   cycles, the read clock limit, the byte format of a 565 pixel on read.
3. If it works, a one-wire read at a guessed 10 to 20 MHz is 0.3 to 0.6 s for a frame in which nothing may be sent, which
   is fine for a still screen and useless for motion.
4. The checksum is cheaper but 8 bits of an undocumented function, and the datasheet asks for 150 ms after the last write.
   It could at best say "the memory changed", not where.

Even a working read stops at the panel's memory. Pixels on the glass still need a camera.

## Speed

A full frame was 868 KB of base64. Now only each row's span goes, in tokens that cover runs and the dither's 4-row repeat
(`core/shot_codec.h`). Encoded from 60 golden frames: 6.7 KB to 48 KB, median 27 KB, about 45 KB on the wire with base64
and headers. A worst-case frame (noise or a long gradient) stays near 600 KB. Time per shot on the board is **not measured
yet**: `bin/figos-board shot` prints it.

## Over Wi-Fi

Not built. USB stays the only path: a remote screenshot is private data, and every path needs consent on the device. The
cheap way when it's wanted: a Link request next to `sys/logs` (`link/link.c`), so it has pairing and encryption already,
with its own on-device yes ("Let Studio Mac see this screen?"), for one host, for 10 minutes, never across a restart, and
off in release builds unless the user turns it on. Link chunks of 3 KB put a median shot at about 15 requests.
