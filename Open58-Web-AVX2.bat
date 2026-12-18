@echo off
rem Double-click to start the AVX2+FMA build (open58-host-avx2.exe): a little faster than Open58-Web.bat, but only for
rem CPUs with AVX2 (Intel Haswell / AMD Ryzen and newer, about 2013 on). If it closes at once, use Open58-Web.bat.
title Open58 Web (AVX2+FMA)
setlocal
set "HOST=%~dp0build\windows-avx2\open58-host-avx2.exe"
set "SITE=%~dp0build\web\site"
if not exist "%HOST%" (
  echo open58-host-avx2.exe is not built yet. Run scripts/build-windows-avx2.sh in Git Bash.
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
  echo open58-host-avx2 exited with an error. If your CPU has no AVX2, use Open58-Web.bat instead.
  pause
)
