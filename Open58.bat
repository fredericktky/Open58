@echo off
rem Open58 on Windows: double-click to scan for video or watch a channel (scripts\windows\kepyur.ps1).
title Open58
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\windows\kepyur.ps1"
