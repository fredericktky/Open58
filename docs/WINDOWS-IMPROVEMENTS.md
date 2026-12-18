# Windows & Decoder Audit Backlog (2026-12-12)

Audit of the analog video pipeline, HDZero reception/UI readiness, and Windows multi-feed (`kepyur-host.exe` + Web UI + `kp_live.exe`) performance prior to live HDZero testing on Windows 11 (AMD Ryzen 7 5800H).

Each item's status says whether it is open, implemented but not yet measured on hardware, or done (measured).

---

## 1. Analog Video Vibration

### 1.1 Vertical 1-line shimmer at 50/60 Hz (`smooth_lines` disabled)
- **Status:** Open — High impact
- **Where:**
  - `native/dsp/video.h` (`PictureOpts::smooth_lines`, defaults to `false`)
  - `native/dsp/video.cpp` (`Decoder::put_part`, calls `double_lines()` when `smooth_lines == false`)
  - `native/dsp/deinterlace.cpp` (`double_lines` vs. `Deinterlacer::smooth`)
  - `native/radio/watch_analog.cpp` (constructs `FrontEnd` and calls `set_picture()` without ever setting `smooth_lines`)
- **Cause:** `DecoderOpts::fields = true` outputs every field (60 Hz NTSC / 50 Hz PAL). With `smooth_lines = false`, `double_lines()` maps both odd and even fields onto the exact same frame rows (`2*r` and `2*r+1`), ignoring the half-line vertical interlace offset between Field A (lower) and Field B (upper). Standard interlaced analog cameras and Betaflight MAX7456 OSD therefore bounce up and down by 1 frame line every field (and jump irregularly when frames are skipped).
- **Planned fix:**
  - Expose `Radio::set_smooth_lines(bool)` (and `smooth` command in `kepyur_host.cpp` / `kepyur_web.cpp` + UI toggle in `HostView.svelte`), defaulting to **`true`** so `Deinterlacer::smooth` places each field on its proper even/odd scanlines and ELA-interpolates the missing lines.
- **Verification:** Watch an analog camera with static horizontal lines / Betaflight OSD text; confirm vertical 50/60 Hz shimmer disappears while `decode_load` remains comfortable.

### 1.2 Subtle horizontal line jitter (~0.5–1 px) from integer HSync edge quantization
- **Status:** Open — Medium impact
- **Where:** `native/dsp/video.cpp` (`Decoder::track` `low_start = now`, `Decoder::on_hsync` `ns = 0.6 * at + 0.4 * pred`)
- **Cause:** HSync falling/rising threshold crossings are recorded at integer sample indices. At 20 MS/s, 1 sample = 50 ns ≈ 0.68 px, and the stiff 60% PLL weight transfers sample quantization and 1-sample threshold noise directly into per-line horizontal position.
- **Planned fix:** Linearly interpolate the sub-sample crossing (`prev_w` → `w` against `thr`) for both leading and trailing HSync edges (~3 float ops per line at ~15.7 kHz).
- **Verification:** Run `ctest -L kp` (`decoder`, `weak_signal`) and compare vertical OSD edges live at 20 MS/s.

---

## 2. HDZero Testing & UI Readiness

### 2.1 540p resolution mismatch (`720x540` vs. `720x536`) in `Kepyur.bat` / `watch.cmd`
- **Status:** Open — Bug (breaks `ffplay` 540p viewing)
- **Where:**
  - `scripts/windows/kepyur.ps1` (line 139: `$size = '720x540'`)
  - `scripts/windows/watch.cmd` (line 5, 17, 29)
  - `native/dsp/hdz/mode.h` (`k540p90crop`, `k540p90`, `k540p60` all output `720 x 536`)
- **Cause:** After the fpvDROID HDZero decoder update, all 540p modes emit 67 × 8 = `536` lines, not `540`. Passing `-video_size 720x540` to `ffplay` causes frames to roll/tear by 4 lines per frame. (`kepyur-host` Web UI reads `w`/`h` dynamically from `KPFR` headers and is unaffected.)
- **Planned fix:** Update `720x540` → `720x536` in `kepyur.ps1` and `watch.cmd`, add a `1080p30` (`1440x1080`) option, consider PAL (`720x576`) note/option, and optionally pass `--antennas best` in `watch.cmd` (currently defaults to 1 antenna, unlike the Web UI which defaults to `best`).

### 2.2 Unsupported HDZero modes fail silently in `FeedTile.svelte`
- **Status:** Open — UX bug
- **Where:** `web/app/src/FeedTile.svelte` (center state card) & `web/app/src/lib/status.js` (`rs.undecoded`)
- **Cause:** `parseStatus()` already populates `rs.undecoded` when `hdz_decoded === false` (e.g., VTX set to `720p50`, `720p30`, `1080p24`), but `FeedTile.svelte` never renders it and only displays *"Waiting for signal"*.
- **Planned fix:** Display *"HDZero mode `<format>` not supported"* whenever `rs?.undecoded` is non-null.

### 2.3 Expand Web UI `Stats` (`S`) overlay for HDZero diagnostics
- **Status:** Open — High value for HDZero testing
- **Where:** `web/app/src/FeedTile.svelte` (stats bar)
- **Cause:** Currently only shows `dsp_load` (resampler A) and `dropped` (USB bank queue). For HDZero, bottlenecks are spread across `fe_load`, `eq_load`, `decode_load`, `resample_b`, and drops occur in `fe_dropped`, `eq_dropped`, `decode_dropped`.
- **Planned fix:** When watching HDZero, display `hdz_format`, `evm_db`, `gain_db`/`level`, `ant_active`, `rs/fe/eq/dec` loads, and `usb/fe/eq/dec` drops.

### 2.4 `OsdView.svelte` reallocates canvas backing store on every OSD tick
- **Status:** Open — Low effort / UI perf
- **Where:** `web/app/src/stage/OsdView.svelte` (line 29)
- **Cause:** `canvas.width = width * dpr; canvas.height = height * dpr;` runs unconditionally inside `$effect` on every `osd` update (up to 20 Hz), reallocating the canvas texture each time.
- **Planned fix:** Only assign `canvas.width` / `canvas.height` when the pixel dimensions actually change.

### 2.5 Expose manual `gain` command in `kepyur-host`
- **Status:** Open — Nice to have for bench testing
- **Where:** `native/tools/kepyur_host.cpp` (`handle_cmd`)
- **Cause:** `handle_cmd` does not forward `gain DB|auto` to `Radio::set_gain()`, which is useful for diagnosing close-range HDZero bench overload.

### 2.6 Practical HDZero bench-testing reminders
- At very close range (<1–2 m on a desk), an HDZero VTX can compress the RTL8812BU even at 0 dB gain (`level > 400–800` RMS), causing dropped frame headers and low FPS. Use 25 mW / add distance or attenuation if `level` clips.
- `Scan` checks HDZero channels at fixed 12 dB; for bench tests where a VTX is very close or very weak, direct `Tune` (`Watch`, which runs auto-gain 0–49 dB) is more reliable than `Scan`.

---

## 3. Windows USB / Kernel Performance (31.7% Privileged CPU & 40 MS/s Stability)

### 3.1 Fix Windows thread priority inversion (USB stream & libusb IOCP vs. DSP)
- **Status:** Implemented, not measured — `boost_thread` maps the usb stream (`nice` -15 or below) to `THREAD_PRIORITY_TIME_CRITICAL`; `libusb_windows.cmake` patches the IOCP thread to the same
- **Where:**
  - `native/radio/radio.cpp` (`boost_thread`, lines 40–45)
  - `third_party/libusb/libusb/os/windows_common.c` (`windows_iocp_thread`, lines 428–559)
  - `native/cmake/libusb_windows.cmake`
- **Cause:**
  - `boost_thread` maps `nice <= -10` to `THREAD_PRIORITY_HIGHEST` (`2`), so `usb stream` (`nice = -19`) gets the exact same priority as all 7 heavy DSP threads (`nice = -10`), confirmed in `logs/win-watch.log`.
  - Meanwhile libusb's `windows_iocp_thread` (which dequeues every WinUSB completion) runs at **`THREAD_PRIORITY_NORMAL` (`0`)**, below every DSP thread! Under 2–3× HDZero load, DSP threads can preempt USB completion handling and miss the 204.8 µs bank deadline.
- **Planned fix:**
  - In `radio.cpp`: map `nice <= -15` (`kUsbNice`) to `THREAD_PRIORITY_TIME_CRITICAL` (or keep USB at `HIGHEST` and drop DSP threads to `ABOVE_NORMAL`).
  - In `libusb_windows.cmake`: patch `windows_iocp_thread` (same build-time patch mechanism as `RAW_IO`) to set `THREAD_PRIORITY_HIGHEST` (or `TIME_CRITICAL`) on startup.

### 3.2 Batch WinUSB IOCP completions with `GetQueuedCompletionStatusEx`
- **Status:** Implemented, not measured
- **Where:** `third_party/libusb/libusb/os/windows_common.c` (`windows_iocp_thread`), patched via `native/cmake/libusb_windows.cmake`
- **Implemented:** Patched `windows_iocp_thread` to dequeue up to 32 `OVERLAPPED_ENTRY` completions per `GetQueuedCompletionStatusEx` syscall, holding `open_devs_lock` and `dev_handle->lock` once per batch and signaling `ctx->event` once per batch.

### 3.3 Stop or throttle idle adapters (currently streaming 40 MS/s while `Mode::Idle`)
- **Status:** Open — High impact for multi-adapter hubs & CPU
- **Where:** `native/radio/radio.cpp` (`Radio::open` line 108 & 163, `Radio::idle` lines 325–329)
- **Cause:** `Radio::open()` immediately starts a 40 MS/s stream (320 MB/s, ~24k IRPs/sec) even though `_mode == Mode::Idle`, and `Radio::idle()` never stops or slows the stream. Any open-but-idle adapter discards 320 MB/s of USB traffic and burns kernel CPU continuously.
- **Planned fix:** Either defer `start_stream()` / stop `_rx` while in `Mode::Idle`, or drop idle adapters to `rate_sel = 5` (2.5 MS/s) if keeping USB warm is preferred.

### 3.4 Reduce idle worker thread wakeups
- **Status:** Open — Low priority / clean-up
- **Where:** `native/radio/watch_analog.cpp` (`decode_analog_loop`), `native/radio/watch_hdz.cpp` (`frontend_loop`, `equalize_loop`, `decode_hdz_loop`)
- **Cause:** Each `Radio` starts all analog + HDZero threads (~13 threads/adapter including `kepyur-host` session threads), and inactive threads wake every 200 ms on `wait_for`.
- **Planned fix:** Wait indefinitely on condition variables when idle (except `_dsp` jam watchdog and `_frontend` only while `fe != nullptr`).

---

## 4. CPU / DSP Performance

### 4.1 Rebuild Windows binaries with AVX2 + FMA (`-march=x86-64-v3`) and fix `-O2` downgrade
- **Status:** Done — measured on an analog recording: decode 183 vs 199 ms and demodulation 22 vs 44 ms per second of signal, the same picture
- **Where:**
  - `native/CMakeLists.txt` (`KEPYUR_ARCH` + `KEPYUR_EXE_SUFFIX`, `-O3` on `kepyur_radio`/`kepyur-host`/`kp_live` when `KEPYUR_ARCH` is set)
  - `scripts/build-windows-avx2.sh` (builds `build/windows-avx2/kepyur-host-avx2.exe` and `kp_live-avx2.exe` with `-march=x86-64-v3`)
  - `Kepyur-Web-AVX2.bat` (launches `kepyur-host-avx2.exe` alongside `Kepyur-Web.bat` for A/B testing; `/api/info` and the Web UI top bar show `SSE2` vs. `AVX2+FMA`)

### 4.2 Widen explicit `f4` SIMD loops to `f8` (AVX2) in HDZero hot paths
- **Status:** Implemented, not measured
- **Where:** `native/dsp/hdz/vec.h`, `native/dsp/hdz/resample.cpp`, `native/dsp/hdz/blocks.cpp`
- **Implemented:** Added AVX2 `f8`/`i8` helpers in `native/dsp/hdz/vec.h`, widened the 24-tap polyphase FIR, `idct<8>`/`idct<16>`, and `colour_line` to 8-wide AVX2, and added a zero-offset fast path (`mix_zero_offset`) in `Resampler::process_at` when `cycles_per_sample_ == 0`.

### 4.3 Vectorize HDZero `unpack16`/`unpack16b` and trim `Best` diversity work
- **Status:** Implemented, not measured
- **Where:** `native/radio/watch_hdz.cpp`, `native/dsp/hdz/select.h`, `native/dsp/hdz/select.cpp`
- **Implemented:** Rewrote `unpack16`/`unpack16b` with split 32-bit vectorisable loops, added `AntennaSelect::process_ahead` (avoiding the 32 KB `AntennaPrep` shift per bank), and skipped unpacking the inactive antenna outside its `STAT` windows (+ `SKEW` tail) when locked cleanly in `Best` mode.

---

## 5. `kepyur-host` + Browser Rendering Pipeline (166 MB/s per 720p60 HDZero Feed)

### 5.1 Remove redundant full-frame copies in `kepyur-host`
- **Status:** Implemented, not measured
- **Where:** `native/tools/kepyur_host.cpp` (`on_frame`, `frame_loop`) & `native/tools/ws_server.h` (`send_binary_with_headroom`)
- **Implemented:** Removed `_assemble` and the per-pixel `| 0xff000000u` pass; `on_frame` now copies once into a decoder-owned `_staging` buffer (outside `_fm`) with 10 bytes of WebSocket header headroom, swaps O(1) into `_pending`, and `frame_loop` sends header + payload in one `send()` call.

### 5.2 Tune Winsock loopback buffers & enable `SIO_LOOPBACK_FAST_PATH`
- **Status:** Implemented, not measured
- **Where:** `native/tools/ws_server.h` (`Connection::upgrade`) & `native/tools/kepyur_host.cpp` (listening socket)
- **Implemented:** Set `SO_SNDBUF` / `SO_RCVBUF` to 4 MB on WebSocket sockets and enabled `SIO_LOOPBACK_FAST_PATH` on the Windows listening socket.

### 5.3 Eliminate JS pixel copy, move `FeedTile` to WebGL2, and pause hidden feeds in Solo mode
- **Status:** Implemented, not measured (RGBX WebGL2 + zero-copy 2D fallback + Solo pause; YUV420 wire format remains a future option)
- **Where:** `web/app/src/lib/hostFeed.svelte.js` (`createWebGLRenderer`, `create2DRenderer`, `paintBinaryFrame`)
- **Implemented:** Removed `imgData.data.set(pixels)`; frames now upload zero-copy straight from the WebSocket `ArrayBuffer` into a WebGL2/WebGL texture (`texSubImage2D` with opaque fragment shader, automatic zero-copy `new ImageData(pixels, w, h)` 2D fallback), and hidden tiles in Solo mode defer `ack` until re-mounted so `kepyur-host` pauses sending invisible frames.

### 5.4 Fix `display` latency measurement in `hostFeed.svelte.js`
- **Status:** Implemented, not measured
- **Where:** `web/app/src/lib/hostFeed.svelte.js` (`paintBinaryFrame`)
- **Implemented:** Computes end-to-end host-to-paint display latency from the `KPFR` `timestamp_ms` header (`Date.now() - ts`, bounded safely against `paintMs`).

### 5.5 Minor edge case: duplicate feed if Refresh is clicked mid-USB3 switch
- **Status:** Open — Minor edge case
- **Where:** `web/app/src/HostView.svelte` (`refreshAdapters`, line 69)
- **Cause:** While an adapter is in `state === 'opening'` during USB 2 → USB 3 re-enumeration, its `feed.port` is still the USB 2 port while `/api/adapters` already lists the new USB 3 port.

### 5.6 Low latency: send the picture in strips, not whole frames (future upgrade)
- **Status:** Implemented, not measured (KPST strip protocol + `lowlat 0|1` command + WebGL2/2D strip rendering + UI toggle)
- **Where:** `native/tools/kepyur_host.cpp` (`on_frame`, `frame_loop`), `web/app/src/lib/hostFeed.svelte.js` (`paintBinaryFrame`, the WebGL2 / 2D renderers)
- **Cause:** The decoder already hands out the picture in strips of about 2 ms (`Frame::y0`, `y1`; Settings → Video → Low latency on Android and Quest, about 13 ms glass-to-glass on a Quest 3S with HDZero). `on_frame` copies each strip into `_staging` but returns until `y1 == height`, so the browser only ever gets whole frames: at least one frame (about 17 ms at 60 fps, 20 ms PAL) of extra delay, plus the WebSocket and the browser's own paint.
- **Planned fix:**
  - `kepyur-host`: a low latency option per feed that sends each strip as it is decoded, as a `KPFR`-style message with `y0`, `y1` and only those rows (a backlog dropped, not sent late).
  - Web UI: paint only those rows (`texSubImage2D` of the strip's rows in WebGL2, `putImageData` with a dirty rectangle in the 2D fallback); a toggle in Settings, as on Android.
  - Optional, as in PlayRX (`github.com/scerstt/PlayRX`, `src/lowlat/lowlat_win.cpp`): the low latency feed's USB / DSP / decode threads in the MMCSS "Pro Audio" class, short queues, and "pause other feeds" so that feed gets the CPU. PlayRX draws each line in a native window instead of a browser, which a browser cannot fully match.
- **Trade-off:** a seam can show across fast motion (new top, older bottom), as on Android.
- **Verification:** compare the `display` latency (`5.4`) with the option on and off on one analog and one HDZero feed, and check the CPU of `kepyur-host` and the browser with four feeds.

---

## Suggested Implementation Order

1. **Batch 1 (Analog quality + HDZero test readiness + easy Windows wins):**
   - `1.1` (`smooth_lines` default on) + `1.2` (sub-sample HSync)
   - `2.1` (`720x536` in `kepyur.ps1`/`watch.cmd`), `2.2` (`undecoded` message), `2.3` (HDZero stats), `2.4` (`OsdView` resize guard)
   - `3.1` (Windows USB + IOCP thread priorities), `3.3` (stop/throttle idle 40 MS/s streams), `4.1` (`-march=x86-64-v3` + `-O3`)
2. **Batch 2 (Multi-HDZero throughput & CPU headroom):**
   - `5.1` (zero-copy `kepyur-host` frame send) + `5.2` (Winsock loopback tuning) + `5.3` (WebGL2 + Solo pause) + `5.4` (true display latency)
   - `3.2` (`GetQueuedCompletionStatusEx` batching in `libusb_windows.cmake`)
   - `4.2` (AVX2 `f8` resampler/IDCT + `offset_hz == 0` fast path) + `4.3` (vectorized `unpack16` + `Best` diversity trim)
3. **Later (future upgrade):**
   - `5.6` (low latency strips from `kepyur-host` to the browser)
