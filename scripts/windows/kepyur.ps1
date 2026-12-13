# Open58 on Windows: a menu around kp_live (build/windows, scripts/build-windows.sh) and watch.cmd.
# Started by Open58.bat in the repository's top folder (double-click it). Windows PowerShell 5.1 or newer.
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$exe = Join-Path $root 'build\windows\kp_live.exe'
$hostExe = Join-Path $root 'build\windows\kepyur-host.exe'
$webSite = Join-Path $root 'build\web\site'
$watch = Join-Path $PSScriptRoot 'watch.cmd'
$lastFile = Join-Path $root 'build\windows\last-watch.txt'

# The 5.8 GHz channels, as pilots call them (the radio's own table: native/radio)
$channels = [ordered]@{}
$bands = @{
  R = 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917
  F = 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880
  E = 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945
  B = 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866
  A = 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725
  L = 5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621
}
foreach ($b in 'R', 'F', 'E', 'B', 'A', 'L') { for ($i = 0; $i -lt 8; $i++) { $channels["$b$($i + 1)"] = $bands[$b][$i] } }

function Stop-WithMessage($text) {
  Write-Host ''
  Write-Host $text -ForegroundColor Red
  Read-Host 'Press Enter to close'
  exit 1
}

if (-not (Test-Path $exe)) {
  Stop-WithMessage "kp_live.exe is not built yet. In Git Bash, in the Open58 folder, run: scripts/build-windows.sh"
}
if (-not (Get-Command ffplay -ErrorAction SilentlyContinue)) {
  Stop-WithMessage "ffplay is missing. Install it with: winget install Gyan.FFmpeg.Essentials (then open this again)"
}

function Invoke-KpLiveStdout($argList) {
  # PowerShell 5.1 turns native stderr into a terminating error under ErrorActionPreference=Stop even with 2>$null
  $prev = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  try {
    return (& $exe @argList 2>$null | Out-String).Trim()
  } finally {
    $ErrorActionPreference = $prev
  }
}

function Get-Adapters {
  $raw = Invoke-KpLiveStdout @('--list', '--json')
  if (-not $raw -or $raw -eq '[]') { return @() }
  $parsed = $raw | ConvertFrom-Json
  if ($null -eq $parsed) { return @() }
  return @($parsed)
}

function Format-Adapter($a) {
  $p = if ($a.port) { $a.port } else { '-' }
  return "bus $($a.bus), port $p  ($($a.speed))  $($a.id)  $($a.model)"
}

function Show-Adapters($adapters) {
  if (-not $adapters.Count) {
    Write-Host 'Adapters: none detected (is an RTL8812BU / T4U v3 plugged in with WinUSB?)' -ForegroundColor Yellow
    return
  }
  Write-Host ("Adapters: {0} connected" -f $adapters.Count) -ForegroundColor DarkCyan
  for ($i = 0; $i -lt $adapters.Count; $i++) {
    $col = if ($adapters[$i].usb -ge 3) { 'Gray' } else { 'Yellow' }
    Write-Host ("  [{0}] {1}" -f ($i + 1), (Format-Adapter $adapters[$i])) -ForegroundColor $col
  }
}

function Select-Adapter($adapters, $prompt = 'Adapter number [1]') {
  if (-not $adapters.Count) {
    Write-Host 'No supported adapter found. Is it plugged in?' -ForegroundColor Red
    return $null
  }
  if ($adapters.Count -eq 1) { return $adapters[0] }
  Write-Host ''
  Show-Adapters $adapters
  while ($true) {
    $v = (Read-Host $prompt).Trim()
    if (-not $v) { return $adapters[0] }
    $n = 0
    if ([int]::TryParse($v, [ref]$n) -and $n -ge 1 -and $n -le $adapters.Count) { return $adapters[$n - 1] }
    Write-Host "  Enter 1..$($adapters.Count)." -ForegroundColor Yellow
  }
}

function Ensure-AdapterUsb3($adapter) {
  if ($adapter.usb -ge 3) { return $adapter }
  Write-Host ("Switching {0} to USB 3..." -f (Format-Adapter $adapter)) -ForegroundColor Cyan
  $args = @('--usb3', '--bus', "$($adapter.bus)", '--wait', '--json')
  if ($adapter.port) { $args += @('--port', "$($adapter.port)") }
  $raw = Invoke-KpLiveStdout $args
  if (-not $raw) { return $adapter }
  $res = $raw | ConvertFrom-Json
  if (-not $res.found) {
    Write-Host "  Adapter disappeared before switching." -ForegroundColor Red
    return $null
  }
  if ($res.status -eq 'requested' -and -not $res.timed_out -and $res.after.usb -ge 3) {
    Write-Host ("  USB 3 ready: bus {0}, port {1}" -f $res.after.bus, $res.after.port) -ForegroundColor Green
    return $res.after
  }
  if ($res.returned_usb2 -or $res.status -eq 'already_tried') {
    Write-Host ("  Stayed on USB 2 at bus {0}, port {1} (USB 2 port or cable?)" -f $res.after.bus, $res.after.port) -ForegroundColor Yellow
    return $res.after
  }
  Write-Host ("  USB 3 switch result: {0} {1}" -f $res.status, $res.detail) -ForegroundColor Yellow
  return $res.after
}

function Read-Mhz($prompt, $allowEmpty = $false) {
  while ($true) {
    $v = (Read-Host $prompt).Trim().ToUpper()
    if ($allowEmpty -and -not $v) { return $null }
    if ($channels.Contains($v)) { return $channels[$v] }
    $n = 0
    if ([int]::TryParse($v, [ref]$n) -and $n -ge 5000 -and $n -le 6100) { return $n }
    Write-Host '  Type a channel such as R4, F2, L1, or a frequency such as 5769.' -ForegroundColor Yellow
  }
}

function Read-Hdz540 {
  $v = (Read-Host 'HDZero picture: 1 = 720p (most VTXs), 2 = 540p  [1]').Trim()
  return $v -eq '2'
}

function Get-AdapterFlags($adapter) {
  if ($null -eq $adapter) { return '' }
  $f = "--bus $($adapter.bus)"
  if ($adapter.port) { $f += " --port $($adapter.port)" }
  return $f
}

function Start-Watch($mhz, $hdz, $is540, $adapter = $null, $newWindow = $false) {
  $kind = 'analog'; $size = '720x484'
  if ($hdz) { $kind = 'hdz'; $size = '960x720'; if ($is540) { $size = '720x540' } }
  $flags = Get-AdapterFlags $adapter
  $line = "$mhz $kind $size"
  if ($flags) { $line += " $flags" }
  $line | Set-Content -Encoding ascii $lastFile

  if ($newWindow) {
    $cmdLine = "`"`"$watch`" $mhz $kind $size $flags`""
    Start-Process -FilePath 'cmd.exe' -ArgumentList '/c', $cmdLine | Out-Null
    Write-Host ("  Started window: {0} MHz ({1}) on {2}" -f $mhz, $kind, (Format-Adapter $adapter)) -ForegroundColor Green
    return
  }

  Write-Host ''
  $where = if ($adapter) { " on bus $($adapter.bus) port $($adapter.port)" } else { '' }
  Write-Host "Watching $mhz MHz ($kind)$where. The picture window opens once the signal is locked." -ForegroundColor Green
  Write-Host 'In the picture: F = full screen, Q = quit. Here: Ctrl+C stops.'
  Write-Host 'Status once a second below ("locked":true and "fps" mean a picture is coming).'
  Write-Host ''
  # through cmd: Windows PowerShell 5.1 would corrupt the binary video piped from kp_live to ffplay
  & cmd.exe /c "`"`"$watch`" $mhz $kind $size $flags`""
}

function Run-ScanOnce($adapter) {
  $adapter = Ensure-AdapterUsb3 $adapter
  if ($null -eq $adapter) { return @() }
  $log = Join-Path $env:TEMP 'kepyur-scan.log'
  $flags = Get-AdapterFlags $adapter
  Write-Host ''
  Write-Host ("Scanning analog and HDZero on bus {0}, port {1} (about 20 seconds)..." -f $adapter.bus, $adapter.port) -ForegroundColor Green
  & cmd.exe /c "`"`"$exe`" --scan both --stop-after 20 $flags 2> `"$log`" > nul`""
  $last = Get-Content $log -ErrorAction SilentlyContinue | Where-Object { $_.StartsWith('{') } | Select-Object -Last 1
  $pilots = @()
  if ($last) {
    $obj = $last | ConvertFrom-Json
    $pilots = @($obj.pilots)
    if ($obj.rx_state -eq 'error') {
      Write-Host ('The adapter reported an error: ' + $obj.rx_error) -ForegroundColor Red
    }
  }
  if (-not $pilots.Count) {
    Write-Host "Nothing found. Is the VTX on, and near? (Full log: $log)" -ForegroundColor Yellow
    return ,@()
  }
  Write-Host ''
  for ($i = 0; $i -lt $pilots.Count; $i++) {
    $p = $pilots[$i]
    $bars = ('#' * [int]$p.bars).PadRight(4, '.')
    Write-Host ('  {0}. {1,-4} {2,6:0} MHz  {3,-7} {4}' -f ($i + 1), $p.name, $p.mhz, $p.kind, $bars)
  }
  return ,$pilots
}

function Start-Scan($adapters) {
  $adapter = Select-Adapter $adapters 'Adapter to scan with [1]'
  if ($null -eq $adapter) { return }
  $adapter = Ensure-AdapterUsb3 $adapter
  if ($null -eq $adapter) { return }
  $pilots = @(Run-ScanOnce $adapter)
  if (-not $pilots.Count) { return }
  Write-Host ''
  $pick = (Read-Host 'Number to watch (Enter = back to the menu)').Trim()
  $n = 0
  if ([int]::TryParse($pick, [ref]$n) -and $n -ge 1 -and $n -le $pilots.Count) {
    $p = $pilots[$n - 1]
    $hdz = $p.kind -eq 'hdzero'
    $is540 = $false
    if ($hdz) { $is540 = Read-Hdz540 }
    Start-Watch ([math]::Round($p.mhz)) $hdz $is540 $adapter $false
  }
}

function Start-MultiWatch($adapters) {
  if (-not $adapters.Count) {
    Write-Host 'No supported adapters found.' -ForegroundColor Red
    return
  }
  Write-Host ''
  Write-Host 'Preparing adapters for multi-window watch...' -ForegroundColor Cyan
  $ready = @()
  foreach ($a in $adapters) {
    $u = Ensure-AdapterUsb3 $a
    if ($null -ne $u) { $ready += $u }
  }
  if (-not $ready.Count) { return }
  # Re-read the clean sorted list after any USB 3 port moves
  $ready = Get-Adapters
  Write-Host ''
  Show-Adapters $ready

  $pilots = @()
  $doScan = (Read-Host 'Scan once with adapter [1] to list active pilots first? (y/N) [N]').Trim().ToUpper()
  if ($doScan -eq 'Y') {
    $pilots = @(Run-ScanOnce $ready[0])
  }

  $plan = @()
  Write-Host ''
  Write-Host 'Assign each adapter a channel (or pilot number from the scan). Press Enter to skip an adapter.' -ForegroundColor Cyan
  for ($i = 0; $i -lt $ready.Count; $i++) {
    $a = $ready[$i]
    Write-Host ("`nAdapter [{0}]: {1}" -f ($i + 1), (Format-Adapter $a)) -ForegroundColor White
    $mhz = $null; $hdz = $false; $is540 = $false
    while ($true) {
      $hint = if ($pilots.Count) { 'Pilot # (1..{0}), channel (e.g. R4), or MHz (Enter = skip)' -f $pilots.Count }
              else { 'Channel (e.g. R4) or MHz (Enter = skip)' }
      $raw = (Read-Host $hint).Trim().ToUpper()
      if (-not $raw) { break }
      $idx = 0
      if ($pilots.Count -and [int]::TryParse($raw, [ref]$idx) -and $idx -ge 1 -and $idx -le $pilots.Count) {
        $p = $pilots[$idx - 1]
        $mhz = [math]::Round($p.mhz)
        $hdz = $p.kind -eq 'hdzero'
        if ($hdz) { $is540 = Read-Hdz540 }
        break
      }
      if ($channels.Contains($raw)) {
        $mhz = $channels[$raw]
      } else {
        $f = 0
        if ([int]::TryParse($raw, [ref]$f) -and $f -ge 5000 -and $f -le 6100) { $mhz = $f }
      }
      if ($null -ne $mhz) {
        $sys = (Read-Host 'System: 1 = analog, 2 = HDZero 720p, 3 = HDZero 540p  [1]').Trim()
        if ($sys -eq '2') { $hdz = $true; $is540 = $false }
        elseif ($sys -eq '3') { $hdz = $true; $is540 = $true }
        break
      }
      Write-Host '  Enter a pilot number, channel (R1..R8, F1..F8, ...), or frequency in MHz.' -ForegroundColor Yellow
    }
    if ($null -ne $mhz) {
      $plan += [pscustomobject]@{ Adapter = $a; Mhz = $mhz; Hdz = $hdz; Is540 = $is540 }
    }
  }

  if (-not $plan.Count) {
    Write-Host 'Nothing selected.' -ForegroundColor Yellow
    return
  }
  Write-Host ''
  Write-Host ("Launching {0} window(s)... Drag each ffplay window to its monitor and press F for full screen." -f $plan.Count) -ForegroundColor Green
  foreach ($item in $plan) {
    Start-Watch $item.Mhz $item.Hdz $item.Is540 $item.Adapter $true
    Start-Sleep -Milliseconds 300
  }
}

function Start-StreamTest($adapters) {
  if (-not $adapters.Count) {
    Write-Host 'No supported adapters found.' -ForegroundColor Red
    return
  }
  $rateIn = (Read-Host 'Rate: 1 = 40 MS/s, 2 = 20 MS/s  [1]').Trim()
  $rate = if ($rateIn -eq '2') { 2 } else { 1 }
  $secIn = (Read-Host 'Duration in seconds [20]').Trim()
  $secs = 20
  [void][int]::TryParse($secIn, [ref]$secs)
  if ($secs -lt 5) { $secs = 5 }

  $targets = @()
  if ($adapters.Count -eq 1) {
    $targets = @($adapters[0])
  } else {
    Write-Host ''
    Show-Adapters $adapters
    $pick = (Read-Host ("Test which? A = all {0} at once, or 1..{0} [A]" -f $adapters.Count)).Trim().ToUpper()
    if (-not $pick -or $pick -eq 'A') {
      $targets = @($adapters)
    } else {
      $n = 0
      if ([int]::TryParse($pick, [ref]$n) -and $n -ge 1 -and $n -le $adapters.Count) { $targets = @($adapters[$n - 1]) }
      else { return }
    }
  }

  # Switch any USB 2 adapters first so parallel tests start cleanly on USB 3
  $ready = @()
  foreach ($a in $targets) {
    $u = Ensure-AdapterUsb3 $a
    if ($null -ne $u) { $ready += $u }
  }
  if (-not $ready.Count) { return }

  Write-Host ''
  Write-Host ("Running {0} s stream test on {1} adapter(s)..." -f $secs, $ready.Count) -ForegroundColor Green
  $runs = @()
  for ($i = 0; $i -lt $ready.Count; $i++) {
    $a = $ready[$i]
    $log = Join-Path $env:TEMP ("kepyur-test-{0}-{1}.log" -f $a.bus, ($a.port -replace '[^0-9A-Za-z]', '_'))
    $flags = Get-AdapterFlags $a
    $p = Start-Process -FilePath 'cmd.exe' -ArgumentList '/c', "`"`"$exe`" --test $rate $secs $flags 2> `"$log`" > nul`"" -PassThru -WindowStyle Hidden
    $runs += [pscustomobject]@{ Adapter = $a; Log = $log; Proc = $p }
  }
  foreach ($r in $runs) { $r.Proc.WaitForExit() }

  Write-Host ''
  Write-Host '=== Stream Test Results ===' -ForegroundColor Cyan
  foreach ($r in $runs) {
    $last = Get-Content $r.Log -ErrorAction SilentlyContinue | Where-Object { $_.StartsWith('{') } | Select-Object -Last 1
    $label = "bus $($r.Adapter.bus), port $($r.Adapter.port)"
    if (-not $last) {
      Write-Host ("  {0}: failed (see {1})" -f $label, $r.Log) -ForegroundColor Red
      continue
    }
    $obj = $last | ConvertFrom-Json
    $t = $obj.test
    if ($null -eq $t) {
      Write-Host ("  {0}: {1} ({2})" -f $label, $obj.rx_state, $obj.rx_error) -ForegroundColor Red
      continue
    }
    $pct = if ($t.expected -gt 0) { [math]::Round(100.0 * $t.banks / $t.expected, 1) } else { 0 }
    Write-Host ("  {0}: {1:0.0} MS/s | {2}/{3} banks ({4:0.0} %) | gaps={5} | restarts={6} | qdrop={7}" -f `
      $label, $t.rate_msps, $t.banks, $t.expected, $pct, $t.seq_gaps, $t.restarts, $t.queue_dropped) -ForegroundColor Green
  }
}

while ($true) {
  $adapters = Get-Adapters
  Write-Host ''
  Write-Host '=== Open58 ===' -ForegroundColor Cyan
  Show-Adapters $adapters
  Write-Host ''
  Write-Host '  1. Scan for video (analog and HDZero), then pick one'
  Write-Host '  2. Watch an analog channel'
  Write-Host '  3. Watch an HDZero channel'
  $last = $null
  if (Test-Path $lastFile) { $last = (Get-Content $lastFile -TotalCount 1).Trim() }
  if ($last) { Write-Host "  4. Watch again: $last" }
  Write-Host '  5. Multi-adapter: open one window per adapter (ffplay)'
  Write-Host '  6. Stream test (40 / 20 MS/s, one or all adapters)'
  Write-Host '  W. Web UI (1-4 feeds in one browser window)'
  Write-Host '  R. Refresh adapter list'
  Write-Host '  Q. Quit'
  $c = (Read-Host 'Choose').Trim().ToUpper()
  switch ($c) {
    '1' { Start-Scan $adapters }
    '2' {
      $a = Select-Adapter $adapters 'Adapter to watch with [1]'
      if ($null -ne $a) { Start-Watch (Read-Mhz 'Channel (e.g. R4) or MHz') $false $false $a $false }
    }
    '3' {
      $a = Select-Adapter $adapters 'Adapter to watch with [1]'
      if ($null -ne $a) { $m = Read-Mhz 'Channel (e.g. R1) or MHz'; Start-Watch $m $true (Read-Hdz540) $a $false }
    }
    '4' {
      if ($last) {
        & cmd.exe /c "`"`"$watch`" $last`""
      }
    }
    '5' { Start-MultiWatch $adapters }
    '6' { Start-StreamTest $adapters }
    'W' {
      if (-not (Test-Path $hostExe)) {
        Write-Host 'kepyur-host.exe is not built yet. Run scripts/build-windows.sh in Git Bash.' -ForegroundColor Red
      } elseif (-not (Test-Path (Join-Path $webSite 'index.html'))) {
        Write-Host 'Web UI is not built yet. In web\app, run: npm ci && npm run build' -ForegroundColor Red
      } else {
        Write-Host ''
        Write-Host 'Starting Open58 host (Ctrl+C to stop)...' -ForegroundColor Green
        & $hostExe --site $webSite --open
      }
    }
    'R' { continue }
    'Q' { exit 0 }
  }
}
