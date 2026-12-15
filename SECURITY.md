# Security

## Reporting a vulnerability

Use GitHub's private vulnerability reporting on this repository: the **Security** tab, then **Report a
vulnerability**. Please don't open a public issue or pull request for a security problem.

Include what is affected (the firmware version from Settings › About or `bin/figos-board version`, the board, the host
library's version), how to reproduce it, and what an attacker can do with it. You will get an answer in the report's
thread.

## Scope

- **The firmware** (`components/figos/`, `main/`): anything that lets another device on the network, a computer on
  USB, a web page, or an app run code, read data or change settings it shouldn't. That includes the Wi-Fi setup
  hotspot and its page, Improv Wi-Fi, the serial console, the HTTPS client, the store and the recovery system.
- **figOS Link** (`link/SPEC.md`, `components/figos/link/`, the host libraries in `link/js` and `link/py`): pairing,
  keys, encryption, grants, and anything that lets a host or a device do what the user did not allow.
- **The WebAssembly sandbox** (`components/figos/sys/wasm_apps.c`, `components/wamr/port/`, `tools/wasm/figos_app.h`):
  an installed app that reads or writes outside its own memory, calls something outside its imports, outlives its time
  limit without being closed, or makes the device restart. The installer's checks are in scope too.

## Not in scope

- C apps compiled into the firmware. They run in the same address space as the OS by design; app ids are not a
  security boundary between them.
- Physical access to the board's flash. Firmware and data are not encrypted, and installed modules are not signed in
  v0.1.
- A key or token compiled into an app's firmware: anyone holding the device can read it.
- Bugs in ESP-IDF, WAMR or other third-party code that figOS does not change: report them to their projects. Tell us
  too if figOS is affected.
