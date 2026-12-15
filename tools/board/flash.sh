#!/bin/sh
# Build and flash an ESP-IDF project: tools/board/flash.py, which works the same on macOS, Linux and Windows (it says
# what it does, its environment variables and its exit codes). Kept so the commands written down still work.
here=$(cd "$(dirname "$0")" && pwd)
exec "${FIGOS_PY:-python3}" "$here/flash.py" "$@"
