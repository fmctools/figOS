# Device profiles

Each file describes one board: its panel, chip, sensors and what was checked on it. `bin/figos sim --profile ID` and
`bin/figos-board --board ID` read them, and `make test` checks the firmware's constants against them
(`tools/check-sensors.py`).

figOS supports two boards: `waveshare-amoled-1.75c.json` and `crowpanel-1.28.json` (`"supported": true`).

`cmf-watch-pro-2.json` is the simulator's model of the CMF Watch Pro 2, whose firmware is `boards/wp2` (not flashed
by `bin/figos-board`). `m5stack-dial.json`, `waveshare-amoled-1.43.json` and `waveshare-amoled-2.06.json` are planning data for possible
boards. They are unsupported (`"supported": false`), and `bin/figos-board flash` refuses them (`--board` and
`FIGOS_BOARD` accept only supported boards). Each file's `status` says what is missing.
