# Plan: several adapters, several screens, one Windows laptop

Goal: plug two or more Wi-Fi adapters into one Windows laptop and watch a different pilot from each, every
picture on its own monitor (or its own window), analog and HDZero.

Status (2026-12-11): Step 1 (`kp_live`, `Radio`, `watch.cmd`, `Kepyur.bat`) and Step 2 (`kepyur-host.exe` +
1–4 feed Svelte Web UI in one browser window) are implemented and verified live with two T4U v3 adapters
simultaneously on separate USB buses (`bus 1 port 5.4` at 99.1 % and `bus 2 port 6` at 99.2 %, 0 restarts at
40 MS/s).

- Driver: the T4U v3 has one device entry on WinUSB (`USB\VID_2357&PID_0115\123456`); the switch to USB 3 keeps it
  (the entry is keyed by serial number), so Zadig is needed once only.
- Build: `scripts/build-windows.sh` cross-builds `build/windows/kp_live.exe` and `wsdr_usbmode.exe` in Docker
  (MinGW-w64 + mipsel binutils), libusb's WinUSB backend from `third_party/libusb` (`native/cmake/libusb_windows.cmake`).
- The cause of the stalls was WinUSB, not the driver install: without the RAW_IO pipe policy WinUSB passes queued
  reads to the USB stack one at a time, and 40 MS/s missed every other bank. With RAW_IO on (patched into the
  build's copy of libusb), stream tests on a USB 3 port: 40 MS/s 90 % of banks (4 restarts in 20 s), 20 MS/s
  97.6 % (1 restart). A browser cannot set RAW_IO, which is why the web version tops out near half of 40 MS/s.
- Most of what 40 MS/s still lost was USB power saving (WINDOWS-USB-POWER.md): stalls that restart the stream.
  With it off, two 20 s tests at 40 MS/s: 97.5 % (1 restart) and 99.5 % (no restart). What is left is the odd bank
  the host collects a fraction of a millisecond late (Windows scheduling).
- The adapter disconnected and reconnected every 10–20 s, even unused: Windows' USB 3 link power management and
  USB selective suspend. Both off in the power plan fixes it: [WINDOWS-USB-POWER.md](WINDOWS-USB-POWER.md).
- Multi-adapter (Step 1): `kp_live --list [--json]` lists connected adapters; `--bus N --port P` selects one
  through `Radio::open(fd, bus, port)` and keeps it on `Radio::reopen()`; `--usb3 --bus N --port P --wait` and
  `--auto-usb3` switch only the targeted adapter and track its new USB 3 port path (tested live on T4U v3:
  `bus 2 port 2` at USB 2 -> `bus 2 port 6` at USB 3, then straight into a 40 MS/s stream). `Kepyur.bat` lists
  connected adapters, can launch one `ffplay` window per adapter (optionally scanning once first), and can run
  parallel stream tests across all adapters.
- Dual-adapter test (2026-12-11): two TP-Link T4U v3 adapters streaming 40 MS/s simultaneously:
  `bus 1 port 5.4` (tracked from `1.4` at USB 2) 99.1 % of banks (0 gaps, 0 restarts) and
  `bus 2 port 6` 99.2 % (0 gaps, 0 restarts). Both also opened simultaneously inside
  `kepyur-host.exe` over two WebSockets (one analog, one HDZero).
- Web UI (Step 2): double-click `Kepyur-Web.bat` (or pick `W` in `Kepyur.bat`) to launch `kepyur-host.exe` on
  `http://127.0.0.1:8080/` with 1–4 live feeds in one browser window (Auto / 1 / 2 / 4 grid, double-click or
  `1`–`4` to solo a feed, `Scan once` + assign pilots to feeds, per-feed Tune modal, HDZero OSD, `S` stats,
  `F` fullscreen).

## Why not WebUSB

- **Throughput.** Every WebUSB transfer goes through JavaScript and the browser. On Windows it carries about
  half of 40 MS/s, so HDZero (40 MS/s) is out, and several adapters in one browser share that same limit.
- **The USB 3 switch.** The 8812BU comes up at USB 2 and `usb3` (`web/kepyur_web.cpp`) switches it to USB 3.
  It re-enumerates, and Windows may treat the USB 3 device as a new one and bind the stock Realtek driver to it
  again, so the browser can no longer open it. Likely cause of "it doesn't work on Windows": unconfirmed.
- **One adapter by design.** The page connects by itself only when exactly one adapter is paired
  (`web/app/src/App.svelte`), and `usb3()` switches the first matching device it finds.

What already helps: wifi-sdr opens a given adapter by USB bus and port
(`third_party/wifi-sdr/src/session.cpp`, `Receiver::open(pid, settings, bus, port, fd)`), and `Radio::open` now
forwards `bus` and `port` and keeps them across `Radio::reopen()`. Native libusb on WinUSB has no browser in the
way, so 40 MS/s and HDZero are realistic.

## Step 0: drivers (setup, no code)

1. In Zadig (Options → List All Devices), put **WinUSB** on each adapter.
2. Let the app (or `wsdr_usbmode`) switch it to USB 3, open Zadig again, and put WinUSB on the device that
   appears after the switch as well.
3. Give each adapter its own fixed USB port: the port is how kepyur will tell them apart.

Check: Device Manager shows each adapter under "Universal Serial Bus devices" with WinUSB, before and after the
switch.

## Step 1: quick multi-screen with `kp_live`

Small change, no new UI. Each adapter gets its own `kp_live` process and its own `ffplay` window.

1. **Build on Windows.** *(Done)* `scripts/build-windows.sh` cross-builds `build/windows/kp_live.exe` and
   `wsdr_usbmode.exe` in Docker (MinGW-w64 + mipsel binutils + in-tree WinUSB libusb with `RAW_IO`).
2. **List adapters.** *(Done)* `kp_live --list [--json]` prints each supported adapter's bus, port path, speed
   (USB 2/3), USB ID, and model.
3. **Pick one.** *(Done)* `--bus N` and `--port 1.4` on `kp_live`, through `Radio::open(int fd, int bus,
   std::string port)` to `rx->open(wsdr::kPid8812bu, s, bus, port, fd)`. `Radio::reopen()` keeps the same
   bus/port, and `status_json()` reports `bus`, `port`, and efuse `mac`.
4. **Switch the right one.** *(Done)* `kp_live --usb3 --bus N --port P [--wait]` and `--auto-usb3` switch only
   the targeted adapter (`native/radio/adapters_usb.cpp`). After the switch, snapshot-diffing against the
   pre-switch adapter list finds the newly enumerated SuperSpeed adapter by USB ID even when its bus/port path
   moves to the USB 3 side of the hub (verified live: `bus 2 port 2` -> `bus 2 port 6`), and logs both.
5. **Measure.** `kp_live --test 1 60 --bus N --port P --auto-usb3` (or menu option `6` in `Kepyur.bat` to test
   one or all adapters at once). Needs a live run with 2+ physical adapters connected.
6. **Watch.** One command per adapter (or menu option `5` in `Kepyur.bat`, which switches each adapter to USB 3,
   optionally scans once on adapter 1, and spawns one window per adapter):

   ```cmd
   scripts\windows\watch.cmd 5732 hdz 960x720 --bus 2 --port 6
   ```

   Drag each `ffplay` window to its monitor and press `F` for full screen.

Done when: two adapters stream at the same time, each its own pilot, each on its own screen, for 10 minutes
without a reopen.

## Step 2: a proper Windows app with the same screens

Keep the Svelte UI (`web/app`), swap WebUSB for a local native helper.

1. **Helper (`kepyur-host.exe`).** Native C++: owns every adapter, one `Radio` per adapter, each on its own
   threads. Serves on `localhost` only:
   - the built site (as `web/serve.mjs` does today), and
   - a WebSocket per adapter: the same text commands the worker takes now (`open`, `channels`, `scan`,
     `watch`, `diversity`, ...), status JSON once a second, frames as binary messages.
2. **Web backend.** A second backend beside `public/worker.js` with the same interface as
   `src/lib/radio.js`, talking to the helper. Picked when the helper answers; WebUSB stays for people
   without it.
3. **One window per adapter.** `http://localhost:8080/?adapter=1.4` (port path), or a picker on the start
   screen listing what the helper sees. Each window remembers its adapter and its last channel.
4. **Screens.** Full screen (`F`) per window. Later: the installed app (PWA, or a WebView2 shell) opens one
   window per adapter on the monitor it was on last time.

Done when: the laptop shows N windows, each with the phone app's screens, each driving its own adapter.

## Packed 40 MS/s: two T4Us on one hub (2026-12-29)

Behind one 10 Gbps hub two T4U v3 lost 10 to 25 % of the banks at 40 MS/s: each bank must leave the chip within
204.8 us, and there it took 201 to 208 (one adapter alone: 188). On Windows, HDZero watches and the stream test now ask
the RTL8812BU for packed samples (`RxSettings::packed`): the raw ADC, 8 bits instead of 12, two samples a word. Both
antennas stay, each adapter sends 160 MB/s instead of 320, and a bank has 409.6 us.

- Measured with both on the hub: 20 s with ~0.2 % and ~0.01 % of the banks lost, no restarts; one HDZero VTX (R2 and
  R5, 540p90) at 90 fps on both at once, where the usual mode gave 0 to 3 fps.
- Costs: less headroom for a strong signal, and no digital channel filter, so what the analog filter leaves of a
  signal 26 MHz or more away folds in: a scan in this mode with one strong VTX on R2 listed R1 and R3 as well (EVM
  about -7 dB). That may be folding, but a scan in the usual mode with no VTX on also listed two ghosts (about -5 dB).
  A real second pilot on a neighbouring channel, long range and long runs: not tested.
- Scans and analog watches keep the usual mode. `KEPYUR_NO_PACK=1` in the environment turns packing off.
- `kp_live --test` counts dropped banks as received (they go on as zeros): the "dropped (N this run)" lines tell.

## Step 3: limits to plan around

See [WINDOWS-PERFORMANCE.md](WINDOWS-PERFORMANCE.md) for live Ryzen 7 5800H CPU measurements, 10 Gbps hub bandwidth math, and GPU/optimization notes.

- **USB bandwidth.** Each adapter at 40 MS/s is a large, steady stream. Spread adapters over different USB
  controllers (both sides of the laptop, a USB-C port), not one hub. Step 1's test says how many fit.
- **CPU.** Each HDZero watch is a full decoder. Diversity **Best** costs less than **Combine**. Expect roughly
  two HDZero or three to four analog streams on a laptop; measure instead of trusting this.
- **Power.** Adapters that drop out under load want a powered hub.
- **Scanning.** Scan with one adapter, then hand out the found pilots to the others: one scan, not N.

## Open questions

- Which driver Windows shows on the adapter after the USB 3 switch (confirms or rules out the Step 0 cause).
- Whether the WebUSB page should stay as the fallback, or the helper becomes the only Windows path.
- How many adapters and monitors the target laptop really has to drive.
