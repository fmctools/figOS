# The foundation: flash, partitions, security, recovery, storage (decision record)

What was measured on the board, what was decided, and how each part is built and tested. Board: Waveshare
ESP32-S3-Touch-AMOLED-1.75C, ESP32-S3 (QFN56) rev v0.2, 8 MB PSRAM, ESP-IDF 5.5.2, figOS with an extra app compiled in
(a product built on figOS, flashed against a local figOS checkout).

## Measured

| What | Result | How |
| --- | --- | --- |
| Physical flash | **32 MB**: GigaDevice GD25Q256 (JEDEC c8 40 19, 2^25 bytes). So the 32 MB partition table is the one. | `esptool flash_id` (`figos-board flash-id`: the serial reader stopped around it): "Manufacturer: c8, Device: 4019, Detected flash size: 32MB"; the firmware's `flash` (esp_flash_read_id, esp_flash_get_physical_size) agrees. Waveshare's factory image (a 32 MB dump) has a table up to 0x1FF0000 and data above 16 MB that doesn't mirror the lower half. |
| RTC | **Not fitted on the 1.75C.** Nothing answers at 0x51. The I2C bus has 0x18 (ES8311), 0x34 (AXP2101), 0x40 (ES7210), 0x5A (CST9217 touch), 0x6B (QMI8658), and no I/O expander. So there is no RTC alarm wake, and time without Wi-Fi is the NVS floor marked unset. | The console's `i2c` (a probe of 0x08–0x77) and `rtc`. Waveshare's schematic for the non-C 1.75 (ESP32-S3-Touch-AMOLED-1.75.pdf) has a PCF85063ATL (U4) with a 32.768 kHz crystal on the shared bus, an RTC_INT net and an I/O expander (EXIO0–7; QMI_INT1 on EXIO6); the 1.75C answers for neither part. `rtc int` (a 2 s countdown with its interrupt, every free GPIO read before and after) is there for a board that has one. |
| Firmware size | A firmware built on figOS with an extra app compiled in: **4,873,799 B (4.65 MiB)**: 3.36 MB of it read-only data (fonts 1.79 MB in libfigos, the app's art 1.15 MB), 1.36 MB code. figOS alone (its reference apps): 3.24 MB. | `idf.py size`, `size-components` |
| Asset volume, if they leave the image | ~2.9 MB (fonts, the extra app's art, icons, the test clip): fits a 4 MiB bank with 1.1 MiB to grow; the image would drop to ~1.9 MB (under the 2.5 MiB goal). | the same |
| Growth headroom (layout 2) | firmware slot 6 MiB: 1.35 MiB (29 %) over today's image with every asset still inside; ~4.1 MiB once assets move out | |
| Flash-write stalls (caches off; auto-suspend off, yield during erase on) | 4 KB sector erase **13–16 ms**; 64 KB block erase **18–31 ms**; 256 B page write **0.5–0.6 ms (≤ 1.5)**; 4 KB write 7.2–8.2 ms in total (16 pages, the caches back on between pages) | the console's `flashbench`, twice, on a partition nothing uses |
| Combined load, internal RAM | lowest **33.2 KB** free, largest DMA block **28 KB** (gates: 32 KB, 16 KB) — before this work's firmware; after: below | a Link session up (Notes host), Weather opened (HTTPS), the extra app's animation running, `mic 4` recording, `tone` played four times over it; the frame loop's 5 s line |

**Flash writes and sound.** Page writes stay under the 10 ms budget; erases don't (13–31 ms). So nothing erases while a sound or a
recording runs: the store collects garbage only when the screen is off (`fig__store_idle`; recording stops with the
screen) or inside a commit that has no room otherwise (rare: idle collection keeps 8 sectors free), and resets erase a
64 KB block a frame on the progress screen, with nothing else running. Flash auto-suspend (GD25Q256 supports suspend)
is the follow-up if over-the-air updates' writes need it.

## Partition layout 2 (32 MiB) — decided

| Name | Type/sub | Offset | Size | What |
| --- | --- | --- | --- | --- |
| nvs | data/nvs | 0x9000 | 24 KB | settings, Wi-Fi, Link's identity and grants (`figsec`): **unchanged from layout 1** |
| otadata | data/ota | 0xF000 | 8 KB | ESP-IDF's boot slot |
| phy_init | data/phy | 0x11000 | 4 KB | |
| nvs_keys | data/nvs_keys | 0x12000 | 4 KB | NVS encryption's keys on a shipped device (unused on development boards) |
| sysrec | data/0x41 | 0x13000 | 8 KB | the system record (two sectors): fault streak, blamed app, quarantine, a reset under way |
| updmeta | data/0x42 | 0x15000 | 8 KB | the update-state record (two sectors; written by the over-the-air updater, not built yet) |
| ota_0, ota_1 | app | 0x20000, 0x620000 | 6 MiB each | firmware A/B |
| assets_0, assets_1 | data/0x43 | 0xC20000, 0x1020000 | 4 MiB each | asset banks, paired with the slots (filled by over-the-air updates, once fonts and other assets leave the image) |
| coredump | data/coredump | 0x1420000 | 256 KB | ESP-IDF's core dump |
| storage | data/0x44 | 0x1460000 | 9.6 MiB | apps' data (the store, below) |
| figstore | data/0x40 | 0x1E00000 | 2 MiB | Link's durable outbox: **unchanged from layout 1** |

nvs and figstore keep layout 1's offsets and sizes on purpose: what must survive the move is where it was, so even a
plain `flash` with the new table keeps it, and the migration only has to verify it. The CrowPanel 1.28 has 16 MiB of
flash and uses layout 2-16 (`partitions-16mb.csv`): the same names and subtypes, two 5.5 MiB firmware slots and no
asset banks (design/os/crowpanel.md).

**Updates and this layout.** Moving to it is a one-time cable reflash (below), before OTA exists. Over-the-air updates, once built, never
change the table. Firmware slot N pairs with asset bank N; updmeta says which pair is active and which is previous.

## Security policy, decided on paper

- **Development boards stay unfused**: no secure boot, no flash encryption, ROM download mode open, JTAG open. Plain USB
  flashing and `figos-board` keep working. Verified on this board before the migration: `espefuse summary` (below).
- **Shipped devices** (not before figOS 1.0, after the OTA power-cut matrix passes): Secure Boot v2 (RSA-3072; the S3 holds up
  to three key digests, so one slot is the release key and one a spare for rotation; revocation of a compromised
  digest is an eFuse burn), flash encryption in **release mode** with the key generated on the device (never leaves
  it), NVS encryption with keys in `nvs_keys` (encrypted, flash-encryption-protected), ROM download mode set to
  **secure download** (flashing only signed images through it), JTAG disabled by eFuse. The USB console stays a
  read-mostly diagnostic channel; destructive console commands need developer mode.
- **Keys**: an offline root key (the maintainer's, on a hardware token, never on a build machine) signs a release key; the release key
  signs images and release manifests; developer keys sign development builds and are accepted only by devices
  with developer mode on. Manifest key ids; rotation by a manifest signed with the old key naming the new.
  Compromise of the release key: the device accepts the spare digest's key once the root signs a rotation manifest;
  the old digest is revoked by eFuse in the update after.
- **Anti-rollback**: ESP-IDF's eFuse secure version is **not** used for ordinary releases (it would make the rollback
  window's previous release unbootable); only a security fix that must never be rolled back bumps it, and its
  manifest says so. Ordinary downgrades are refused by the manifest's minimum version.
- **Recovery under the policy**: development boards: hold BOOT at reset, then `figos-board flash`/`migrate`. Shipped
  boards: secure download mode accepts only signed images, so USB recovery is `figos flash --recovery` with a signed
  release; safe mode (below) needs no tools at all.

## Storage — decided

Three stores, each with one job:

| Store | What | Why separate |
| --- | --- | --- |
| **Settings** (NVS, `settings_get/set`, the system's `figsec` namespace for secrets) | small device preferences, Wi-Fi, accounts and Link's identity | ESP-IDF's NVS is already atomic per key and holds the Wi-Fi driver's own data; secrets stay out of apps' reach |
| **The store** (`storage`, `fig_store_*`, API 1.19) | apps' data: keys and values per app, transactions, quotas, a data version | apps need multi-key atomicity, quotas and a full-disk answer NVS doesn't give; a full store never touches settings or Link |
| **figstore** (Link's, `lk_store.c`) | durable messages and files waiting for a computer | its records are streams with acknowledgements; its quota is Link's (`outbox_bytes`) |

The store (`core/store.c`): a log of CRC'd records on a ring of 4 KB sectors, Link's store's design (nothing rewritten
in place; garbage collected oldest sector first; an ERASE record written before each erase so a half-erased sector is
erased again, never read). A transaction's records carry its number and count only once its COMMIT record, written
last, is on flash; one change is a single self-committing record. Room and the app's quota (256 KB unless
`fig_app_t.store_quota` says) are checked before anything is written: `FIG_ERR_FULL` / `FIG_ERR_QUOTA` and nothing
changed. A value is up to 3,968 B; a transaction up to 16 changes and 16 KB; 1,024 keys on the device. Versioned data:
`fig_store_version(app)` and `fig_store_txn_version(t, v)` (the migration and the new version in one commit). Apps that
keep data in settings today (Notes' list, 2048's game) move to it later; settings stay for preferences.

Tested on the Mac (`figos-host sys-test`, in `make test`): a 4-key commit cut at every one of its 247 write points,
garbage collection and a half-done erase included, leaves the old state or the new one, whole, every time, and an
acknowledged commit is never lost; 2,000 overwrites through garbage collection; quota, full disk (all or nothing,
committed data intact), clear, reopen.

**How the store survives garbage collection.**

- *Transactions spanning sectors and garbage collection*: collection copied a sector's live values
  as self-committing records and erased it, and at the next open the COMMIT of a transaction that had started in that
  sector counted fewer records than it names and dropped the rest: committed keys lost with no power cut. Now the
  COMMIT also names the sequence of the sector its first record went to (6 bytes; the 2-byte COMMIT of before still
  reads, exact count only). Collection is oldest sector first and copies every live value of a sector to the head
  before erasing it, so a COMMIT whose first sector is gone (its sequence older than the oldest sector there, and what's
  left of the transaction starting that oldest sector) has had the gone part's live values carried forward: the open
  applies what's left. Tests: five 16 × 1,000 B transactions (five sectors each) and singles, every sector collected in
  turn with a reopen after each step (120 steps, three rounds, more big commits between); 200 big commits through the
  collection commits do themselves, reopened every 20; a cut at each of 31,982 write points (bytes and erases) of a
  multi-sector commit that collects first and of idle collection on its own: before or after, whole, an acknowledged
  commit never lost. With the old rule the same tests lose 3,191 keys and mix 4,091 cuts.
- *Collection inside a commit is bounded*: 16 steps (~50 ms each at most: a 4 KB copy and an erase), then `FULL` with
  nothing written; the idle collection (screen off) catches up. The frame loop's task watchdog is 3 s.
- *The open reads each sector once, whole* (a 4 KB read through a 4 KB internal buffer taken for the open,
  `part_bulk`, not 256 B pieces; ERASE marks are noted as sectors are replayed, and a pending one, which names an older
  sector already replayed, makes a second pass without that sector: only after a cut or a failed erase). A nearly full
  9.6 MiB store (2,460 of 2,464 sectors in use): 4,924 reads (2,464 headers, 2,460 sectors), 10.1 MB, 68 ms on the Mac,
  ~0.74 s on the board estimated from its measured reads (below); the open feeds the watchdog as it goes. ERASE marks
  are kept per sector, so none is ever dropped (the old 256-mark cap); collection never erases a sector whose pending
  marks it can't carry (8 a sector).
- *Key and quota accounting by the transaction's ordered effect*: at 1,024 keys, delete-one-add-one
  fits; the same new key twice counts once; a CLEAR frees the app's keys first; the index is updated from the ops
  themselves, not read back.
- `make fuzz` (in `make test`, AddressSanitizer and UndefinedBehaviorSanitizer): 2,000 damaged store images (bit flips,
  half-erased sectors, headers from elsewhere, records with valid CRCs and hostile fields) opened, a commit made and
  reopened each.

## Diagnostics

- **Reset reasons**: every boot logs `recovery: boot: <reason>[ in <app>]; fault streak N; …` and keeps it for the
  safe screen and Settings › System ("Last restart: a crash in Notes").
- **Attribution**: before every app callback (on_start, on_frame, on_lock, on_open, the buttons, and every screen
  callback through nav's CALL) the OS writes the app's pointer to RTC memory (`fig__blame_push/pop`), which a panic or
  a watchdog reset keeps. At the next boot a panic, task-watchdog, interrupt-watchdog or RTC-watchdog reset is blamed
  on that app, unless the core dump says the crashed task wasn't the frame loop (`main`). The pointer is trusted only
  with the same firmware (the ELF's SHA-256 is kept beside it).
- **Crash dumps**: ESP-IDF's core dump (ELF, CRC) to `coredump` on any panic or watchdog. figOS reads it itself
  (`core/cdinfo.c`, plain `esp_partition_read`): ESP-IDF's `esp_core_dump_get_summary` maps the partition, read garbage
  on this firmware and then crashed, and called at boot that was a boot loop (found on the board, 2026-10-25). The reader checks
  every bound by subtraction against the dump's own ELF extent (no sum can wrap), the
  CRC-32 over the whole dump checked, the ELF identity (32-bit LE core file for Xtensa, 52-byte header, 32-byte program
  headers) and both notes by name and type required, and the firmware's own ELF SHA-256 must match the dump's; anything
  less is *unknown*: a panic is then nobody's (no quarantine), only the streak counts. A dump is believed once (its
  size and stored CRC kept in sysrec: the same dump at the next panic means that crash left none), and the guard is in
  flash, not RTC memory: the dump being read is recorded before the read, so a boot that dies reading it marks it toxic
  and it isn't read again until another replaces it (the old flag cleared itself after one boot, and on a watchdog
  reset). `make fuzz`: 100,000 images (torn at every 64th byte, hostile offsets near 2^32 in every header field, random
  mutations with and without a recomputed CRC): no read outside the partition, every parse bounded; the dump saved
  from the board (36 KB) parses whole. `figos-board coredump` asks
  the firmware for it over the console (`@CD` base64 lines: the serial reader is never broken), saves it and decodes
  it with `esp-coredump` and the matching ELF: `flash` and `migrate` keep every flashed ELF in
  `FIGOS_BOARD_DIR/elf/<sha256>.elf`. A dedicated 1.9 KB dump stack (internal) because many tasks' stacks are in PSRAM.
- **Logs**: every ESP-IDF log line goes into a 64 KB ring in PSRAM, redacted as it's taken (a value after pass,
  password, psk, token, secret, key, auth or bearer, a quoted one whole to its closing quote; any run of ≥ 24
  base64/hex characters; the values of the settings `console_secret` names, e.g. the Wi-Fi password and an app's server
  token); its last 1.5 KB also in RTC memory, so the lines before a crash are in the next boot's ring. Redaction fails
  closed: a line it can't redact (no memory) is dropped and counted. The secrets' values are registered when NVS opens
  (before Wi-Fi, Link or any app), when `console_secret` names a key, and when `settings_set` gives one a new value
  (before it's written); the last 16 are kept. Export: the console's `logs [N]`, and over Link `sys/logs` (SPEC §5.7;
  `host.deviceLogs()` in link/js, `device_logs()` in link/py) **only with the user's yes on the device**: a host's first
  request is refused (`DENIED`) and the device asks "Send this device's logs to <host>?"; a yes lasts 10 minutes for
  that host alone and isn't kept across a restart. A factory reset's end wipes the ring, the RTC tail and the secrets'
  values. The raw USB console still prints unredacted lines: it's the developer's cable. A task with under 2 KB of
  stack left isn't captured (counted).
- **Internal RAM cost**: the core dump's stack and state 2.7 KB, the rest under 0.6 KB (every buffer in PSRAM, the
  boot record and log tail in RTC memory). Measured on the board after: below.

## Safe mode and recovery

- **Fault streak** (sysrec, flash: survives power-off): +1 for each boot that ended in a panic or a watchdog; 60 s of
  healthy uptime clears it. **A streak of 4 starts safe mode**, so a crash loop is in safe mode by the 5th boot.
- **Apps' fault history** (sysrec, separate from the streak): each fault blamed on an app counts for that
  app; **an app blamed twice is quarantined**: not started, not in the launcher, tiles or faces, no Link; Settings ›
  System (and the safe screen) offer "Turn on <app>". An hour of uptime clears every app's count (a crash a day isn't a
  crash loop); turning an app back on clears its own. So an app that crashes a minute after every boot (the streak
  cleared each time) is turned off at its second crash.
- **The watchdog watches the boot**: the frame loop's task is on the 3 s task watchdog from fig_run's first
  line, fed between the boot's stages (the board's set-up on core 1 waited for in 250 ms steps, at most 10 s), and
  fed before each app's `on_start` alone, inside its blamed region: an `on_start` that hangs is a task-watchdog reset
  blamed on that app (quarantined at its second). `crash app ID hang start` tests it.
- **Safe mode**: no app (built-in ones too), no Wi-Fi, no Link, no store; the recovery screen only, drawn with the
  fonts inside the firmware image (when assets move to a bank, the safe screen keeps its font in the image). Rows:
  Restart (normally), Turn on <quarantined app>, Reset network, Reset app data, Factory reset, the last restart's
  reason. The buttons only turn the screen on.
- **By hand**, without holding BOOT at reset: the bottom button 5 times within 3 s in the first 10 s after boot;
  Settings › System › Restart in safe mode; the console's `safe` (`safe off` leaves). The presses are counted from the
  start of the boot (a small poll task until the frame loop takes over, through the store's open and every on_start),
  and the apps wait: while presses
  are coming, until their 3 s are up, and after a boot that ended in a fault 2 s in any case (the manual recovery
  window: an app that hangs at start can't keep the gesture from working).
- **NVS that can't be read is never erased**: `NO_FREE_PAGES` or `NEW_VERSION_FOUND` (a downgrade) used to
  erase the whole partition at boot, safe mode included. Now the partition is kept as it is, settings read as defaults
  and can't be written, and the boot is safe mode ("The settings are from a newer firmware"); only Factory reset (a
  journaled, confirmed reset) erases it.
- **Resets are a journal** in sysrec: the intent is written, the board restarts, and the next boot runs the steps on a
  progress screen (a 64 KB block a frame), recording each finished step. A power cut anywhere repeats the unfinished
  step at the next boot; the reset can't be abandoned silently. Each block
  is read back erased before the step moves past it, and a block that won't erase (5 tries) never gets skipped: the
  reset stops, its step kept and `reset_err` journaled, and the board restarts into safe mode with Retry and Cancel.
  Key steps report every NVS failure (`settings_set`/`settings_erase_namespace` return it) and are checked after
  (Wi-Fi's keys and ESP-IDF's `nvs.net80211` read back empty; no app key left). A journal write that fails stops the
  reset where it is, on its screen ("Reset stopped"), nothing more erased; the end is written and read back from a
  fresh open of sysrec before the restart.

| Reset | Steps | Keeps |
| --- | --- | --- |
| Network | the `ssid`/`pass` settings, ESP-IDF's Wi-Fi copy (`nvs.net80211`) | apps, data, settings, Link pairings |
| App data | the `storage` partition; every settings key not in the system list (`recovery.c` SYSTEM_KEYS) | Wi-Fi, accounts (hub, token), Link pairings, device settings |
| Factory | figstore (pending private data), storage, coredump, nvs_keys, nvs (every namespace: identity, grants, credentials, settings); then the system record (quarantine, streak) | the installed firmware |

Console tests (development builds): `crash panic`, `crash app ID [hang]` (that app crashes inside its own callback on
every boot it runs), `crash boot` (a crash in the system at every boot until safe mode), `crash off`; `reset
network|appdata|factory [cut STEP]` (restarts the chip halfway through STEP, as a power cut); `boot` (the record),
`boot unq ID`.

## Turning a stuck board off

Holding the top button 10 s always turns the board off: the AXP2101 does it alone, so it works through any hang, even
one before figOS's code runs. It's on at every boot (`board_pmu_guard`, fig_run's first line) and never switched off
(decided 2026-10-31 and reversible: until then it went off after 15 s of healthy running so an app could hold the
button longer, which left a hang after a reset with no way out but the battery). With USB power in, whether the rails
really drop is to be measured (`crash freeze`). Apps keep a top-button hold under 10 s: an app that records while the button is held stops before 9 s.

## Recovering a board over USB

**A silent board usually isn't hung** (root-caused 2026-10-31). The "hangs after the bootloader" of 2026-10-25 to 31 were
the serial link, with the firmware running: on the third, safe mode was working on the screen while the port stayed
silent, input did nothing, esptool's resets were ignored and USB control requests were still answered. A USB reset from
the Mac brought the console back with no chip reset. figOS's own serial reader held DTR and RTS low: with them low a restart went silent once in 8 and once in 14 (a safe-mode
loop); with the lines left high as the open leaves them (`tools/board/serial.py`) the same loop ran 60 restarts clean.
That isn't all of it: it went silent once more with them high, during a reset's erase, and the reset finished on its own.
The mechanism inside the USB-Serial-JTAG unit isn't known. Tried and ruled out: the flash chip's reset (still silent),
dropping off the bus from the bootloader (still silent) and from `fig_run` (the reader's reopen then reset the chip,
losing safe mode and the reset reason: USB_UART_CHIP_RESET).

When it's silent: the serial reader resets the USB link itself when a command goes unanswered for 4 s, and
`figos-board recover` does it by hand (`tools/board/usb-reenumerate.c`, the firmware keeps running); `flash` and the
esptool calls do it between rounds.

**A crash during flash operations, found the same way** (2026-10-31): ESP-IDF's CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION
releases a lock in PSRAM from the tick interrupt when USB start-of-frames stop, which panics if the caches are off
("Cache disabled but cached memory region accessed"). It hit a reset's erase twice, and the journal came through it
(safe mode, Try the reset again, finished). It's off: `core/pm.c` keeps light sleep off on USB power from the PMU's VBUS.

No button combination is needed. `figos-board flash` (and every esptool call in `figos-board`) connects with
`--before default_reset`, then the USB-JTAG unit's own `--before usb_reset`, four rounds, waiting up to 20 s for the port
after each: that reaches a board whose firmware crashes or loops at boot. `figos-board recover` does the same and
restarts it. A build that failed is never flashed (an older image isn't written). A cut flash leaves "No bootable app
partitions": flash again. A crash loop ends in safe mode by the 5th boot on its own; holding the bottom button there is
the power menu (Leave safe mode, Restart, Turn off).

## The one-time migration

`figos-board migrate [PROJECT]`: builds; stops the serial reader;
reads the board's table; backs up nvs, otadata, phy_init and figstore to `FIGOS_BOARD_DIR/backups/<time>/` with a
manifest of SHA-256s (read back against it); writes the **migration record** (0x1F000, a sector no table has in layout
1 or 2: "running", with the backup's name) and reads it back; flashes the bootloader, the new table, the firmware
(ota_0) and an initial otadata; erases every new data partition but nvs and figstore, and ota_1; puts nvs and figstore
back if layout 2 had moved them (it doesn't), then reads both back and compares them byte for byte with the backup,
writing the backup again on any difference; marks the record "done"; keeps the ELF; restarts the board and prints its
first `recovery: boot:` line. `--dry-run` takes the backup and prints the plan. A run that finds the record "running"
(the one before was cut) resumes with that run's backup (its hashes checked) and erases every new partition
again, whatever the table says: table equality alone no longer says the migration finished. `figos-board restore DIR`
writes a backup's nvs and figstore back, checking every file's SHA-256 against the manifest and each partition on the
board (its kind and size) before the first erase. `tools/board/test_migrate.py` (in `make test`): the whole
migration on a 32 MiB board in memory, cut at each of its 16 flash operations (half written or half erased) then run
again; the cut right after the new table; restores of a good backup, one with a bit flipped and one onto another size
(refused, nothing written).

## Results on the board (2026-10-25)

| Test | Result |
| --- | --- |
| Security eFuses before the migration | unfused: SECURE_BOOT_EN false, SPI_BOOT_CRYPT_CNT disabled, DIS_DOWNLOAD_MODE false, DIS_USB_JTAG and DIS_PAD_JTAG false, SECURE_VERSION 0 (`espefuse summary`, read only) |
| The migration, layout 1 → 2 (`figos-board migrate`) | done; nvs and figstore read back byte for byte equal to the backup; the board booted on layout 2 (`flash` lists the 13 partitions); Wi-Fi joined the saved network with no setup; both paired host apps reconnected on their own (Notes Host at boot, Controller Host when its app opened) |
| A queued note across the reflash | queued with Link's sends held (`link hold on`, then `notes add …`: 1 waiting, 200 bytes on flash), migrated, delivered at the first session after boot: the note is in Apple Notes ("Migration test note 2026-10-25 kept across the layout 2 reflash") and Notes on the device shows it saved (rev 1) |
| The store on the board | `store test`: a two-key commit and read-back, twice (1 sector in use, 2,463 free) |
| The log ring | `logs 8` prints the ring's last lines; `boot` prints the record |
| Internal RAM, this firmware | lowest 33.7–34.0 KB free in use (gate 32 KB), DMA largest 28 KB; the static cost +4.6 KB of DIRAM, mostly the core dump's (above) |
| A crash loop (`crash app timer`: Timer's on_frame aborts at every boot) | 4 boots in a row ended in a panic; the 5th booted **safe mode** ("It restarted 4 times after errors"); each panic wrote a core dump (21–38 KB), which `esp-coredump info_corefile -t raw` decodes with the kept ELF (crashed task `main`, abort in `recovery_crash_hook`) |
| Attribution of that loop to Timer | failed on 2026-10-25 (`esp_core_dump_get_summary` read garbage, then crashed at boot, in a loop). Passed 2026-10-31 with `core/cdinfo.c`: `crash app timer`: "a crash in Timer", task `main`, from a whole dump of this firmware; quarantined at its second crash |
| Hangs (2026-10-31) | `crash app timer hang`: task watchdog after 3 s, blamed on Timer, quarantined at the second. `crash app level hang start`: the same at boot, inside on_start. `crash irq`: the interrupt watchdog, no app blamed |
| Safe mode (2026-10-31) | `crash boot` reached it at a streak of 4 (started from streak 2). 5 presses of the bottom button at ~7 s after boot, injected from the console. By finger: the list scrolls, Restart asks first |
| Resets with a cut (2026-10-31, 11-01) | Network: cut mid-step, resumed, Wi-Fi gone. App data: cut mid-erase, resumed through a crash (below) and Try the reset again; store empty; a later cut in its key step ran with the USB silent, so only its end state was seen. Factory: cut in storage, resumed, every step logged; ring empty, no previous boot's lines, ssid not set, 0 paired; nvs and figstore then restored from the backup: Wi-Fi up, 2 paired, both hosts connected, a note round trip into Apple Notes |
| Still to run on the board | the 10 s hold in `crash freeze` (needs the device in hand); `migrate` resuming from a real cut (tested in `tools/board/test_migrate.py` only); the store's open on a nearly full store (0.74 s is an estimate; the empty store opens in 115 ms) |
