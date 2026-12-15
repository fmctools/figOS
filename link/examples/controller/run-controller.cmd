@echo off
rem Runs the figOS Controller host on Windows (double-click it, or run it from a terminal); Ctrl-C stops it.
cd /d "%~dp0"
node controller.ts %*
