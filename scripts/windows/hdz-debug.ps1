# HDZero debug capture: record the raw stream from the adapter, log the live status, then decode the recording
# offline and write a video of exactly what the decoder made, so blocky / boxed frames can be stepped through.
#   powershell -ExecutionPolicy Bypass -File scripts\windows\hdz-debug.ps1 -Mhz 5695 [-Seconds 4] [-Antennas 2]
#                                                                          [-Bus N -Port P] [-Gain DB|auto] [-Png]
# Output, all named hdz-YYYYMMDD-HHMMSS:
#   rec\<name>.cs16 + .json (+ -b.cs16)  the raw IQ (40 MS/s: 160 MB a second per antenna)
#   logs\<name>-live.log                 kp_live's status JSON once a second while recording (-v)
#   logs\<name>-replay.txt               hdz_replay's status (frames, EVM, dropped, mode) and OSD/link
#   logs\<name>-replay.mkv               the decoded frames, lossless (ffplay it, press S to step a frame)
#   logs\<name>-png\                     with -Png: every decoded frame as a PNG
param(
  [Parameter(Mandatory = $true)][double]$Mhz,
  [double]$Seconds = 4,
  [ValidateSet('1', '2', 'best')][string]$Antennas = '1',
  [int]$Bus = -1,
  [string]$Port = '',
  [string]$Gain = '',
  [switch]$Png
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$kp = Join-Path $root 'build\windows\kp_live.exe'
$replay = Join-Path $root 'build\windows\hdz_replay.exe'
foreach ($exe in $kp, $replay) {
  if (-not (Test-Path $exe)) { throw "$exe is missing: run scripts/build-windows.sh in Git Bash" }
}
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) { throw 'ffmpeg is missing: winget install Gyan.FFmpeg.Essentials' }

$name = 'hdz-' + (Get-Date -Format 'yyyyMMdd-HHmmss')
$recDir = Join-Path $root 'rec'; $logDir = Join-Path $root 'logs'
New-Item -ItemType Directory -Force $recDir, $logDir | Out-Null
$prefix = Join-Path $recDir $name
$liveLog = Join-Path $logDir "$name-live.log"
$replayTxt = Join-Path $logDir "$name-replay.txt"
$mkv = Join-Path $logDir "$name-replay.mkv"

$need = [math]::Ceiling($Seconds * 160) * $(if ($Antennas -eq '1') { 1 } else { 2 })
$free = [math]::Floor((Get-PSDrive ((Get-Item $recDir).PSDrive.Name)).Free / 1MB)
if ($free -lt $need + 500) { throw "Need about $need MB free for the recording, only $free MB left" }

# 1. Record (kp_live stops by itself once the recording's .json is written)
$kpArgs = "--watch $Mhz --kind hdz --auto-usb3 --record $Seconds `"$prefix`" -v"
if ($Antennas -ne '1') { $kpArgs += " --antennas $Antennas" }
if ($Gain) { $kpArgs += " --gain $Gain" }
if ($Bus -ge 0) { $kpArgs += " --bus $Bus" }
if ($Port) { $kpArgs += " --port $Port" }
Write-Host "Recording $Seconds s of HDZero on $Mhz MHz (about $need MB)... keep the VTX on and showing the problem" -ForegroundColor Cyan
cmd /c "`"$kp`" $kpArgs 2> `"$liveLog`""
if (-not (Test-Path "$prefix.json")) { Get-Content $liveLog -Tail 20; throw "No recording made: see $liveLog" }
$meta = Get-Content "$prefix.json" -Raw | ConvertFrom-Json
Write-Host "Recorded: $($meta.samples) samples, shift $($meta.shift_hz) Hz, $($meta.antennas) antenna(s)"

$last = Get-Content $liveLog | Where-Object { $_ -like '{*' } | Select-Object -Last 1
Write-Host "Last live status: $last" -ForegroundColor DarkGray

# 2. Decode offline: status + OSD/link
$rArgs = "`"$prefix.cs16`" --offset $($meta.shift_hz)"
if ($meta.antennas -ge 2 -and (Test-Path "$prefix-b.cs16")) { $rArgs += " --b `"$prefix-b.cs16`"" }
Write-Host 'Decoding the recording...' -ForegroundColor Cyan
cmd /c "`"$replay`" $rArgs --osd > `"$replayTxt`" 2>&1"
Get-Content $replayTxt | Select-Object -First 2

# 3. The decoded frames to a lossless video (and PNGs)
$status = Get-Content $replayTxt -TotalCount 1
if ($status -notmatch 'mode (\S+( crop)?) speed') { throw "Decoder found no mode: see $replayTxt" }
$mode = $Matches[1]
$size = if ($mode -like '720p*' -or $mode -like '960x720*') { '960x720' } elseif ($mode -like '1080p*') { '1440x1080' } else { '720x536' }
$fps = if ($mode -match 'p(\d+)') { $Matches[1] } else { '60' }
Write-Host "Mode $mode -> $size at $fps fps, writing $mkv" -ForegroundColor Cyan
$ff = "ffmpeg -hide_banner -loglevel error -y -f rawvideo -pixel_format rgb0 -video_size $size -framerate $fps -i -"
cmd /c "`"$replay`" $rArgs --frames 2>nul | $ff -c:v ffv1 `"$mkv`""
if ($Png) {
  $pngDir = Join-Path $logDir "$name-png"
  New-Item -ItemType Directory -Force $pngDir | Out-Null
  cmd /c "ffmpeg -hide_banner -loglevel error -y -i `"$mkv`" `"$pngDir\f%05d.png`""
  Write-Host "PNGs in $pngDir"
}

Write-Host ''
Write-Host 'Done. Files:' -ForegroundColor Green
Write-Host "  recording  $prefix.cs16"
Write-Host "  live log   $liveLog"
Write-Host "  decode     $replayTxt"
Write-Host "  video      $mkv   (ffplay it; S steps one frame, Space pauses)"
Write-Host 'Look at "dropped" in the live log and the decode: dropped banks or a low EVM (above about -15 dB) give boxes.'
