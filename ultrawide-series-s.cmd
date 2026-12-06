@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0mods\ultrawide\play.ps1" -SeriesS %*
set "result=%errorlevel%"
pause
exit /b %result%
