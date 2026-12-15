#!/bin/zsh
# Runs the figOS Home host in Terminal (figOS Home, the HomeKit bridge, is opened when it's needed).
cd "$(dirname "$0")" && exec node home.ts
