@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0mods\ultrawide\play.ps1" %*
set "result=%errorlevel%"
pause
exit /b %result%
