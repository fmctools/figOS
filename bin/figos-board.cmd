@echo off
rem The board over USB on Windows: `bin\figos-board ...` from PowerShell or cmd, the same as `py bin\figos-board ...`.
setlocal
where py >nul 2>nul
if %errorlevel%==0 (py -3 "%~dp0figos-board" %*) else (python "%~dp0figos-board" %*)
exit /b %errorlevel%
