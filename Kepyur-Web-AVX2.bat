@echo off
rem Double-click to start the optional AVX2+FMA build (kepyur-host-avx2.exe) for A/B cross-testing against Kepyur-Web.bat.
title Kepyur Web (AVX2+FMA)
setlocal
set "HOST=%~dp0build\windows-avx2\kepyur-host-avx2.exe"
set "SITE=%~dp0build\web\site"
if not exist "%HOST%" (
  echo kepyur-host-avx2.exe is not built yet. Run scripts/build-windows-avx2.sh in Git Bash.
  pause
  exit /b 1
)
if not exist "%SITE%\index.html" (
  echo Web UI is not built yet. In web\app, run: npm ci ^&^& npm run build
  pause
  exit /b 1
)
echo Starting Kepyur Host AVX2+FMA (close this window or press Ctrl+C to stop)...
"%HOST%" --site "%SITE%" --open
if errorlevel 1 (
  echo.
  echo kepyur-host-avx2 exited with an error.
  pause
)
