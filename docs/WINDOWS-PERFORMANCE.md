# Windows performance notes (multi-feed analog & HDZero)

Measured on an **AMD Ryzen 7 5800H** (8 cores / 16 threads, Zen 3) running `kepyur-host.exe` + Web UI on Windows 11 (2026-12-11).

## Live measurement: 3× analog (`kepyur-host.exe` + Edge)

12.3-second active sampling window (all 3 feeds rendering live in Microsoft Edge):

| Metric | Measured | Notes |
|---|---|---|
| `kepyur-host.exe` | **27.3%** (**4.37 logical cores**) | 40 threads, 168.3 MB RAM |
| `msedge` (Web UI) | **8.9%** (**1.43 logical cores**) | Rendering 3 live WebSocket feeds |
| **System Total CPU** | **59.9% avg** | min `50.7%` / max `72.1%` |
| **Kernel / Privileged** | **31.7% avg** | Interrupt `1.9%`, DPC `5.4%` |

Top `kepyur-host.exe` threads (% of 1 logical core):
- 4 threads at `50.9–52.0%`
- 5 threads at `33.7–39.7%`
- 3 threads at `11.1–11.4%`

No single thread was bottlenecked, but Windows WinUSB + xHCI kernel/driver overhead (`31.7%` privileged time) and Edge rendering (`1.43` cores) were a large share of total CPU.

## Four live HDZero feeds (Ryzen 7 5800H, 2026-12-29)

Two T4U v3 (packed) and one MT7921AU split in two, VTXs on R1 and R2 (540p90), one antenna a feed, 8 s windows. A script took
the pictures in place of a browser, so nothing was drawn.

| Build | Pictures decoded | `open58-host` | Whole PC |
|---|---|---|---|
| SSE2 | all (90 a second) | 8.3 cores | 75 % |
| SSE2 | 30 a second | 5.1 cores | 42 % |
| AVX2 | all | 6.8 cores | 69 % |
| AVX2 | 30 a second | 4.2 cores | 39 % |

With no signal the same four feeds (AVX2) take 2.9 cores: USB and the resamplers, which go on whatever is shown.
In one window the T4U on R1 fell to 9 pictures a second at an EVM of -8 to -10 dB with no USB loss, while the MT7921AU had R1
at -23 dB: its signal, not the PC. Interference from the strong R2 next to it is possible (packed has no channel filter).

## Expected HDZero performance & 4-feed feasibility (Ryzen 7 5800H)

(Written before the measurement above.)


- **HDZero vs. analog:** HDZero streams at **40 MS/s** (2× analog's 20 MS/s USB rate) and runs a heavier DSP pipeline (polyphase resampler, 1024-pt OFDM FFT, pilot tracking, equalizer + Viterbi OSD, DCT block decode + colour at `960×720@60`).
- **4× HDZero on a 5800H:** **Unlikely to fit reliably as currently built.** Because 3× analog already averages ~60% total CPU (peaks 72%) and 31.7% kernel time, 4× HDZero (~2.67× the USB traffic plus heavier DSP and higher-res rendering) will saturate the CPU and Windows USB/kernel stack.
- **Practical ceiling on a 5800H (current SSE2 build):**
  - **Analog:** 3–4 feeds comfortably.
  - **HDZero:** ~2 feeds reliably (possibly 3 on **Best** diversity).

## USB 3 bandwidth & hub limits (RTL8812BU)

Each RTL8812BU sends **8 bytes per sample** (both antennas' I/Q):

| Mode | Sample rate | Payload rate | Transfers/sec | Bank deadline |
|---|---|---|---|---|
| **HDZero** | 40 MS/s | **320 MB/s** (`2.56 Gbps`) | ~20,000 / s | `204.8 µs` (~163–177 µs wire time) |
| **Analog** | 20 MS/s | **160 MB/s** (`1.28 Gbps`) | ~10,000 / s | `~390 µs` |

### Can one 10 Gbps hub run 3× 5 Gbps adapters?
- **3× HDZero on one 10 Gbps hub (`960 MB/s`):** **Almost certainly no.** Real-world USB 3.2 Gen 2 bulk throughput tops out around ~950–1,000 MB/s, and contention between three adapters (~60,000 transfers/sec) will routinely push banks past their tight `204.8 µs` deadline, causing dropped banks and stream restarts.
- **2× HDZero on one 10 Gbps hub (`640 MB/s`):** **Realistic** with a **powered** 10 Gbps hub.
- **Mixed on one 10 Gbps hub:** `1× HDZero + 2× Analog` (`640 MB/s`) is fine; `2× HDZero + 1× Analog` (`800 MB/s`) is borderline.
- **4-adapter layout:** Split **2 + 2** across separate USB controllers (`bus 1` and `bus 2` in `kp_live.exe --list`), using powered 10 Gbps hubs where two adapters share a port, with Windows USB power saving disabled ([WINDOWS-USB-POWER.md](WINDOWS-USB-POWER.md)).

## GPU acceleration (NVIDIA CUDA)

- **Hardware video decoders (NVIDIA NVDEC / AMD VCN): Not possible.** HDZero is a proprietary RF OFDM + 16QAM + custom DCT-block format, not H.264/HEVC/AV1.
- **NVIDIA CUDA (built in, on by itself where there is an NVIDIA card):** the HDZero front end (resampler, sync, FFT, equalizer,
  demapper, doubts) runs on the card, 24 banks (4.92 ms) of a feed at a time, 8 with low latency, through one scheduler for all
  feeds. `nvcuda.dll` is loaded at run time and the kernels are in the program (`native/dsp/hdz/cuda_kernels.cu`, compiled to
  `cuda_kernels_ptx.h` by `scripts/build-cuda-ptx.sh`): nothing to install. A feed the card cannot keep up with goes on on the CPU.
- **The web page draws HDZero itself.** The host sends the pictures still coded (`KPHZ`, 48 bytes for 16 x 8 pixels, a tenth of
  their pixels: `hdz::block_rows`), and the page's GPU decodes them (`web/app/src/lib/hdzBlocks.js`, WebGL 2), whatever card it
  is. Without WebGL 2, or with an OBS viewer that has not said it can, pixels are sent as before.
- **Switches:** `--no-cuda` or `KEPYUR_NO_CUDA=1`; `KEPYUR_CUDA_STAGES=blocks|resample|equalize|split|full|all`;
  `KEPYUR_CUDA_DEVICE=N`; `KEPYUR_SCHED_STAT=1` prints the scheduler's batches.

### The two HDZero decoders (Settings → Advanced; `hdz_compare`, `host_bench --decoder 0|1`; 2026-12-29, the same PC)

One antenna, 540p90. CPU in cores, for one feed's decoding, and for the whole host with six simulated ones, coded pictures:

| | Open58's | fpvDROID's newer |
|---|---|---|
| On the CPU | 0.35 to 0.39 | 0.45 to 0.6 |
| With CUDA | 0.09 to 0.11 | 0.14 to 0.17 |
| Six feeds with CUDA | 1.2, 87 fps each | 1.3, 84 to 87 fps each |

The newer one asks the GPU twice a batch instead of once: what decides stays on the CPU (`native/dsp/hdz2/cuda_push.inc`).

### Six HDZero feeds (Ryzen 7 5800H, RTX 3050 Laptop, 2 x 8 GB DDR4-3200; 2026-12-29)

**Simulated:** `open58-sim`, the real host with made-up adapters that play `rec/vtx-540p90.cs16` (540p90) in real time, AVX2
build. No USB, so its cost comes on top; no run with six real adapters yet. CPU in cores by cycle counts: Windows' own process
times are counted in ticks of 15.6 ms and miss most of such short work.

| Six feeds at 540p90 | Pictures a feed | Host | Whole PC |
|---|---|---|---|
| CPU decoder, pixels sent, nothing drawn | 15 to 33 | 12.6 | 100 % |
| CUDA as first built, pixels sent, nothing drawn | 89 | 3.8 | 42 % |
| CUDA now, coded pictures, nothing drawn | 88 | 0.9 | 15 % |
| CUDA as first built, **drawn by the page** (Edge) | 20 | 5.1 | 68 to 75 % |
| CUDA now, **drawn by the page** | 75 to 86 | 2.0 to 2.8 | 33 to 57 % |
| ... with low latency | screen updated 106 times a second | 2.5 | 44 % |
| CPU decoder now, drawn by the page | 61 to 64 | 8.7 | 94 % |

Nine feeds: about 50 pictures a second each (78 % of the PC). The page was measured in a headless Edge at 1920 x 1080.

What six feeds ran out of was not computing but **the PC's memory**: 16 GB/s of copying when idle, 3.9 with the page drawing six
feeds of pixels, and every thread that moves samples then took 3 to 5 times as long. A laptop's built-in GPU draws from the same
memory. So:

- pictures go to the page coded (835 -> 77 MB/s), and it draws once a screen refresh, not once a picture;
- with one antenna the stream thread keeps only that antenna's samples, half the size, and they go straight into memory the card
  reads (two copies fewer);
- the DSP thread is woken for 8 banks, not for each (29,000 wake-ups a second with six feeds);
- the MT7921AU's splitter stays on the CPU: on the card three adapters took 1.24 cores for 1.40, but halved the memory speed left
  to the rest (13.3 -> 6.9 GB/s) and fell behind (94 % of real time).

To measure again: `hdz_feeds REC.cs16 --feeds 6 [--no-cuda] [--free] [--look]` (decoders alone; `--look` counts pictures of
noise), `open58-sim` with `KP_SIM_FILE`, `KP_SIM_CENTRE`, `KP_SIM_FEEDS`, and `host_bench PORT HZ SECONDS PID --coded`.
