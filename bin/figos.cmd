@echo off
rem figOS's app tools on Windows: `bin\figos ...` from PowerShell or cmd, the same as `py bin\figos ...` (bin/figos).
setlocal
where py >nul 2>nul
if %errorlevel%==0 (py -3 "%~dp0figos" %*) else (python "%~dp0figos" %*)
exit /b %errorlevel%
