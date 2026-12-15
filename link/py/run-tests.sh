#!/bin/sh
# The Python library's tests: crypto (RFC vectors), Noise (cacophony), Link's vectors byte for byte, durable rules and
# vectors, loopback over TCP, and the firmware's own Link code (tools/link/figlink) against this library.
cd "$(dirname "$0")" && exec "${PYTHON:-python3}" -m unittest discover -s tests -v "$@"
