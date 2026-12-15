#!/bin/zsh
# Runs the figOS Notes host in Terminal, so macOS asks for Automation (Terminal → Notes) in Terminal's name.
cd "$(dirname "$0")" && exec node notes.ts
