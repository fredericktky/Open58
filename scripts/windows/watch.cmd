@echo off
rem Watch one frequency live on Windows: kp_live (build/windows, scripts/build-windows.sh) into an ffplay window.
rem   scripts\windows\watch.cmd 5769                           analog on 5769 MHz
rem   scripts\windows\watch.cmd 5732 hdz                       HDZero on R3 (720p60 picture: 960x720)
rem   scripts\windows\watch.cmd 5732 hdz 720x540               HDZero sent at 540p
rem   scripts\windows\watch.cmd 5732 hdz 960x720 --bus 1 --port 18   pick a specific adapter
rem Extra kp_live options go after the size, e.g. --bus N --port P --antennas 2. Status JSON goes to the console once a second.
rem The pipe runs in cmd on purpose: Windows PowerShell 5.1 corrupts binary data piped between two programs.
setlocal
rem (before the shifts below: shift moves %0 too)
set "KP_LIVE=%~dp0..\..\build\windows\kp_live.exe"
set MHZ=%~1
if "%MHZ%"=="" set MHZ=5769
set KIND=%~2
if "%KIND%"=="" set KIND=analog
set SIZE=%~3
if "%SIZE%"=="" (if /i "%KIND:~0,3%"=="hdz" (set SIZE=960x720) else (set SIZE=720x484))
set EXTRA=
set PORT_TAG=
shift & shift & shift
:more
if "%~1"=="" goto run
if /i "%~1"=="--port" set "PORT_TAG= [port %~2]"
set EXTRA=%EXTRA% %1
shift
goto more
:run
if not exist "%KP_LIVE%" (echo kp_live.exe is not built: run scripts/build-windows.sh in Git Bash & exit /b 1)
"%KP_LIVE%" --watch %MHZ% --kind %KIND% --auto-usb3 --frames%EXTRA% | ffplay -hide_banner -loglevel error -window_title "Open58 %MHZ% MHz %KIND%%PORT_TAG%" -f rawvideo -pixel_format rgb0 -video_size %SIZE% -framerate 60 -fflags nobuffer -flags low_delay -i -
