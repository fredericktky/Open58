@echo off
rem Double-click to start Open58 (kepyur-host.exe) and open the 1-4 feed Web UI in your browser.
title Open58 Web
setlocal
set "HOST=%~dp0build\windows\kepyur-host.exe"
set "SITE=%~dp0build\web\site"
if not exist "%HOST%" (
  echo kepyur-host.exe is not built yet. Run scripts/build-windows.sh in Git Bash.
  pause
  exit /b 1
)
if not exist "%SITE%\index.html" (
  echo Web UI is not built yet. In web\app, run: npm ci ^&^& npm run build
  pause
  exit /b 1
)
echo Starting Open58 Host (close this window or press Ctrl+C to stop)...
"%HOST%" --site "%SITE%" --open
if errorlevel 1 (
  echo.
  echo kepyur-host exited with an error.
  pause
)
