#!/bin/zsh
# Runs the figOS Controller host in Terminal, so macOS asks for Accessibility in Terminal's name.
cd "$(dirname "$0")" && exec node controller.ts
