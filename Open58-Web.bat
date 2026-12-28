@echo off
rem Double-click to start Open58 (open58-host.exe) and open the Web UI (1-9 feeds) in your browser.
title Open58 Web
setlocal
set "HOST=%~dp0build\windows\open58-host.exe"
set "SITE=%~dp0build\web\site"
if not exist "%HOST%" (
  echo open58-host.exe is not built yet. Run scripts/build-windows.sh in Git Bash.
  pause
  exit /b 1
)
if exist "%SITE%\index.html" (
  "%HOST%" --site "%SITE%" --open
) else (
  "%HOST%" --open
)
if errorlevel 1 (
  echo.
  echo open58-host exited with an error.
  pause
)
