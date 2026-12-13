# Open58

**Watch FPV video on your phone, Meta Quest or Windows PC, analog and HDZero, with a USB Wi-Fi adapter.**

Open58 is a fork of [Kepyur](https://github.com/gilankpam/kepyur) by gilankpam. It adds a native Windows app that
watches up to four adapters at once (see [Windows app](#windows-app)). The Android and Quest apps
and the web version are built from this fork (see [Get it](#get-it) and [Web version](#web-version)).

![Scanning: live HDZero video on the left, the channels found so far on the right](docs/scanning.jpg)

<img src="docs/manual-tune.jpg" width="49%" alt="Tune manually: the channel grid, with recent channels on the left"> <img src="docs/settings.jpg" width="49%" alt="Settings: video options, each marked if it costs more CPU">

Plug a TP-Link Archer T4U v3 into your phone or headset, hit Scan, and it finds every analog and HDZero
video signal in the air and shows you the one you pick. Spectate a race, follow a friend's flight, or keep an
eye on your own quad, with no goggles and no receiver module.

## What it does

- **Analog and HDZero in one app.** One scan finds both: analog across the 5.8 GHz bands (NTSC and PAL, in
  colour) and HDZero on Raceband and the Lowband (720p60, 540p90, 540p60 and 1080p30, at the VTX's 4:3 or 16:9, with
  the pilot's OSD drawn over the picture).
- **Meta Quest 3 / 3S.** An immersive mode with the picture fixed in front of you like goggles, over black or
  your room (passthrough). Adjust the picture size and distance to taste.
- **Two antennas.** The adapter's two antennas are combined for a cleaner picture that holds through fades
  (Settings → Video → Diversity → Combine). Best is there if you want less CPU: it receives on the better
  antenna alone. For now the change from one antenna to the other is a bit rough on HDZero: the picture can
  glitch briefly when it switches.
- **Built for spectating.** Your last-used channels on the start screen, a manual tune grid, signal and
  latency at a glance, warning stripes at the screen's edges when the signal fades, and the last frame kept on screen after a
  signal loss, so you can see where the drone went down.
- **Low latency.** Measured and shown on screen: about 13 ms on a Quest 3S with HDZero.
- **On Windows, natively.** One to four adapters on one PC, each feed in its own tile, analog and HDZero, at
  the full 40 MS/s (see [Windows app](#windows-app)).
- **In the browser too.** The [web version](https://fredericktky.github.io/Open58/) runs the same receiver in
  Chrome or Edge on a computer, analog and HDZero, with the phone app's screens: a laptop ground station
  with nothing to install. It also works offline and can be installed as an app.

## What you need

- A supported **USB Wi-Fi adapter** (see below).
- An **Android phone** (Android 10 or newer, 64-bit) with a USB-C OTG adapter, or a **Meta Quest 3 / 3S**.

## Supported Wi-Fi adapters

| Adapter | USB ID | Status |
|---|---|---|
| TP-Link Archer T4U v3 | `2357:0115` | Tested |
| TP-Link Archer T3U | `2357:012d` | Tested |
| TP-Link Archer T3U Plus | `2357:0138` | Tested |
| Other RTL8812BU adapters with Realtek's own ID | `0bda:b812` | Should work, untested |

Have another USB 3 adapter that [devourer](https://github.com/OpenIPC/devourer) supports? It can be supported
too: [open an issue](https://github.com/gilankpam/kepyur/issues) with the adapter's name and USB ID.

## Get it

Download from Open58's [Releases page](https://github.com/fredericktky/Open58/releases), under the
**Open58 main** pre-release:

- `open58-android.apk` for Android phones
- `open58-quest.apk` for the Meta Quest 3 / 3S (sideload it with developer mode on)
- `open58-windows.zip` for Windows PCs: unzip it and double-click `Kepyur-Web.bat` or `Kepyur-Web-AVX2.bat` (see
  [Windows app](#windows-app))

They are built from `main` on every push and replaced each time. The APKs are debug builds of the same app as
Kepyur's, so if Kepyur is installed, uninstall it first. Kepyur's own signed releases are on
[its Releases page](https://github.com/gilankpam/kepyur/releases). See what changed in the [changelog](CHANGELOG.md).

On the Quest, open the channel list and settings by pinching with your left hand, palm toward you, or by
pressing the left controller's ≡ button.

## Web version

**https://fredericktky.github.io/Open58/**: plug the adapter into your computer, click Connect, and use your
monitor as the video receiver. Works in Chrome and Edge on macOS and Linux (Firefox and Safari have no WebUSB, and on Windows it
currently fails). It is the phone
app in a browser window: analog and HDZero (with its OSD), both antennas, the channel panel, manual tune,
Settings and the readout.

- **At the field without internet:** open the page once at home. After that it loads offline, and Chrome or
  Edge can install it as an app (the install icon in the address bar).
- **Keys:** `C` the channel list, `S` stats, `F` full screen, `Esc` closes. Move the mouse over the picture for
  Tune, Stats and Settings.
- **HDZero needs a fast enough computer** and a steady USB 3 link at 40 MS/s. If yours can't keep up, the
  picture stutters and the readout and edges say so (dropped frames, "USB link unstable"). Analog is watched at
  20 MS/s, which leaves the link twice the time.

- **Windows: the web version does not work at the moment.** WebUSB fails on Windows, so use the native
  [Windows app](#windows-app) instead. It needs the same one-time driver swap: replace the adapter's driver with
  WinUSB using [Zadig](https://zadig.akeo.ie/) (Options → List All Devices → the adapter, e.g. "802.11ac NIC"
  with USB ID 2357 0115 → WinUSB → Replace Driver).
- **Linux:** keep the `rtw88_8822bu` driver off the adapter and give your user access to it (a udev rule).
- **macOS:** nothing to set up.

## Windows app

A native Windows build that drives the adapters directly through WinUSB. It reaches the full 40 MS/s that the
browser cannot, and watches several adapters at once.

- **Download:** `open58-windows.zip` from the [Releases page](https://github.com/fredericktky/Open58/releases), and
  unzip it anywhere. Or build it yourself: run `scripts/build-windows.sh` (and `scripts/build-windows-avx2.sh` for the
  AVX2 build) in Git Bash (needs Docker), then
  `npm ci && npm run build` in `web/app`.
- **Run:** double-click one of the `.bat` files (close one before starting another: they all want the adapters):

  | File | What it starts | Use it when |
  |---|---|---|
  | `Kepyur-Web.bat` | `kepyur-host.exe`, the standard build, and the 1-4 feed view in your browser | Start here. Runs on any 64-bit Intel or AMD CPU. |
  | `Kepyur-Web-AVX2.bat` | `kepyur-host-avx2.exe`, the same app built for newer CPUs (AVX2+FMA) | Your CPU is an Intel Haswell / AMD Ryzen or newer (about 2013 on): it can decode a little faster. If it closes at once, your CPU lacks AVX2: use `Kepyur-Web.bat`. |
  | `Kepyur.bat` | A console menu around `kp_live.exe` | Scanning or watching one channel without the browser (needs ffplay). |

  Every build keeps the app off CPUs 0 and 1, where Windows runs the USB driver, so the adapter's stream is not
  starved. To compare without it, set `KEPYUR_ALL_CORES=1` before starting.
- **Driver:** swap the adapter's driver for WinUSB once with [Zadig](https://zadig.akeo.ie/) (steps under
  [Web version](#web-version)).
- **Details:** [several adapters](docs/WINDOWS-MULTI-ADAPTER.md), [USB power saving](docs/WINDOWS-USB-POWER.md)
  and [performance](docs/WINDOWS-PERFORMANCE.md).

## Known issues

- **Quest:** the picture freezes for about 2.5 s once every one to four minutes while the app restarts the
  adapter. How often depends on the USB-C adapter between the headset and the Wi-Fi adapter, so try another
  one or a shorter path.
- **HDZero: some channels show small boxes.** The adapter can only tune in 5 MHz steps. On a channel between two
  steps, its own centre lands inside the HDZero signal and damages a few blocks of every frame. The HDZero goggles
  are not affected.

  | Before the fix | With the fix |
  |---|---|
  | ![R1, 540p90, before: small grey and coloured boxes all over the picture](docs/hdzero-r1-before.jpg) | ![The same frame with the fix: most of the boxes gone](docs/hdzero-r1-after.jpg) |

  *The same frame on R1 (540p90, one antenna), decoded from one recording before and after the fix.*

  | | Channels |
  |---|---|
  | Clean | R2, R7, E1, F1, F2, F4, L5 |
  | Some boxes | R1, R3, R4, R5, R6, R8, L1, L2, L3, L4, L6, L7, L8 |

  Open58 cleans up most of it, and **Hide broken blocks** (Settings; on by default) hides most of the boxes that
  are left. For a fully clean picture, put the VTX on one of the clean channels. Details:
  [docs/HDZERO-OFF-GRID-CHANNELS.md](docs/HDZERO-OFF-GRID-CHANNELS.md).

## Building and technical notes

How it works, how to build it, and the measurements behind it are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Credits

- **[Kepyur](https://github.com/gilankpam/kepyur)** by gilankpam: the project Open58 is forked from.
- **[fpvDROID](https://github.com/Auburn/fpvDROID)** by Auburn, another fork of Kepyur. Much of the receiver is theirs:
  - **The analog Auto gain**: starts at 30 dB on a weak signal, goes up at once when it fades and down 15 dB after a
    second at the receiver's ceiling. Ported from their
    [pull request #95](https://github.com/Auburn/fpvDROID/pull/95) (`native/radio/analog_gain.h`), together with
    its test traces (`native/tests/gain_tests.cpp`).
  - The analog decoder's weak-signal work and comb filter, the repair of the adapter's blind spot, and the choice
    of antenna on a weak signal.
  - The HDZero decoder as it is now: its modes, the whole last row and the VTX's picture shape.
- **[Play RX](https://github.com/scerstt/PlayRX)**: fpvDROID's picture processing came from it.
- **[wifi-sdr](https://github.com/snokvist/wifi-sdr)** and **[devourer](https://github.com/OpenIPC/devourer)**: they turn
  the adapter's Wi-Fi chip into a software-defined radio, which Open58, like Kepyur, stands on.

## License

GPL-2.0 (wifi-sdr is GPL-2.0-only): see [LICENSE](LICENSE). The fonts included from other projects are listed
with their licenses in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Open58 and Kepyur are independent projects, not affiliated with or endorsed by HDZero, Divimath, TP-Link or Meta.
