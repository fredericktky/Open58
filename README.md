# Open58

**Watch FPV video on your phone, Windows PC or Meta Quest, analog and HDZero, with a USB Wi-Fi adapter.**

Open58 is a fork of [Kepyur](https://github.com/gilankpam/kepyur) by gilankpam. Its main addition is a **native
Windows app** that drives the adapter directly, without the browser, and watches several adapters at once
(see [Windows app](#windows-app)). The Android and Quest apps and the web version are built from this fork too
(see [Get it](#get-it) and [Web version](#web-version)).

## Clear HDZero video with the MT7921AU

**On HDZero channels where the usual RTL8812BU adapters show boxes, a MediaTek MT7921AU adapter gives a clean picture.**

| RTL8812BU | MT7921AU |
|---|---|
| ![HDZero on R5 with an RTL8812BU: small grey, white and coloured boxes all over the picture](docs/hdzero-r5-rtl8812bu.jpg) | ![The same moment with an MT7921AU: a clean picture, no boxes](docs/hdzero-r5-mt7921au.jpg) |

*One HDZero VTX on R5 (5806 MHz), received by both adapters at the same time in the Open58 Windows app.*

**Why:** the RTL8812BU tunes only in 5 MHz steps, so it receives R5 at 5805 MHz, and its own centre lands inside the
HDZero signal and damages the picture. That happens on 13 of the 20 HDZero channels ([which ones](#known-issues)). The
MT7921AU tunes to the exact frequency, 5806 MHz, as the goggles do, so the cause is gone instead of being cleaned up
afterwards.

It works in the [Windows app](#windows-app). HDZero has been compared on R5 so far; the other channels should be the same.
See the [supported adapters](#supported-wi-fi-adapters) and [what to know about this one](#mt7921au-notes). It is
possible because of [BirriaSDR](https://github.com/luigifcruz/BirriaSDR) (see [Credits](#credits)).

> **Tried the web version on Windows and it didn't work?** That's expected: on Windows, WebUSB keeps dropping
> the adapter's data, on analog as well as HDZero. Use the native Windows app instead. It runs the same
> receiver, at the full 40 MS/s, and needs nothing but the download and a one-time driver swap. Start at
> [Windows app: quick start](#quick-start).

Plug a TP-Link Archer T4U v3 into your phone or headset, hit Scan, and it finds every analog and HDZero
video signal in the air and shows you the one you pick. Spectate a race, follow a friend's flight, or keep an
eye on your own quad, with no goggles and no receiver module.

## What it does

- **Analog and HDZero in one app.** One scan finds both: analog across the 5.8 GHz bands (NTSC and PAL, in
  colour) and HDZero on Raceband and the Lowband (720p60, 540p90, 540p60 and 1080p30, at the VTX's 4:3 or 16:9, with
  the pilot's OSD drawn over the picture).
- **Meta Quest 3 / 3S** (tested by Kepyur's author only, see [Get it](#get-it)). An immersive
  mode with the picture fixed in front of you like goggles, over black or your room (passthrough). Adjust the picture size and distance to taste.
- **Two antennas.** The adapter's two antennas are combined for a cleaner picture that holds through fades
  (Settings → Video → Diversity → Combine; on Windows, [Settings](#settings) → Best picture). Best is there if you want less CPU: it receives on the better
  antenna alone. For now the change from one antenna to the other is a bit rough on HDZero: the picture can
  glitch briefly when it switches.
- **Built for spectating.** Your last-used channels on the start screen, a manual tune grid, signal and
  latency at a glance, warning stripes at the screen's edges when the signal fades, and the last frame kept on screen after a
  signal loss, so you can see where the drone went down.
- **Low latency.** Measured and shown on screen: about 13 ms on a Quest 3S with HDZero (Kepyur's measurement).
- **On Windows, natively.** A real Windows app, not a web page: several adapters on one PC, each feed in its own
  tile, analog and HDZero, at the full 40 MS/s. It [sets itself up](#settings) for the number of adapters you plug in. It works where the web version fails on Windows (see
  [Windows app](#windows-app)).
- **In the browser too.** The [web version](https://fredericktky.github.io/Open58/) runs the same receiver in
  Chrome or Edge on macOS and Linux, analog and HDZero, with the phone app's screens: a laptop ground station
  with nothing to install. It also works offline and can be installed as an app.

## What you need

- A supported **USB Wi-Fi adapter** (see below).
- One of:
  - an **Android phone** (Android 10 or newer, 64-bit) with a USB-C OTG adapter,
  - a **Meta Quest 3 / 3S** (tested by Kepyur's author only),
  - a **Windows 10 / 11 PC** (64-bit) with a USB 3 port, for the [native app](#windows-app),
  - a **Mac or Linux computer** with Chrome or Edge, for the [web version](#web-version).

## Supported Wi-Fi adapters

| Adapter | USB ID | Status |
|---|---|---|
| TP-Link Archer T4U v3 | `2357:0115` | Tested |
| TP-Link Archer T3U | `2357:012d` | Tested |
| TP-Link Archer T3U Plus | `2357:0138` | Tested |
| Other RTL8812BU adapters with Realtek's own ID | `0bda:b812` | Should work, untested. The T4U v3 and both T3Us are RTL8812BU adapters too, so what is said about that chip here goes for them |
| MediaTek MT7921AU adapters with MediaTek's own ID | `0e8d:7961` | **Best for HDZero.** Tested on Windows: HDZero on R5, analog on R1 and R8. Android built but not run |
| COMFAST MT7921AU | `3574:6211` | Same chip, should work, untested |

### MT7921AU notes

This is the adapter to get for HDZero: [see the comparison](#clear-hdzero-video-with-the-mt7921au).

- It needs a USB 3 port; it does not stream at USB 2. On a phone that means a USB-C port with USB 3.
- On Windows it needs the WinUSB driver, like the others ([quick start](#quick-start)).
- It works in the Windows app, not in the web version: a browser cannot send the USB requests this chip needs. The
  Android and Quest apps have the code for it, but have not been run with one.
- Open58 receives with one of its antennas for now. The RTL8812BU adapters use both.
- On a laptop, keep the charger in. On battery, the laptop it was tested on paused USB for 5 ms every few seconds, longer
  than this chip can hold.

Have another USB 3 adapter that [devourer](https://github.com/OpenIPC/devourer) supports? It can be supported
too: [open an issue](https://github.com/fredericktky/Open58/issues) with the adapter's name and USB ID.

## Get it

Download from Open58's [Releases page](https://github.com/fredericktky/Open58/releases), under the
**Open58 main** pre-release:

- `open58-android.apk` for Android phones
- `open58-quest.apk` for the Meta Quest 3 / 3S (sideload it with developer mode on). **Only tested by Kepyur's
  author, gilankpam, not by me:** I don't have a Quest. The Quest features and notes here come from Kepyur. If
  something breaks on the Quest, I can't look into it, so use it as it is. Kepyur's own
  [Quest release](https://github.com/gilankpam/kepyur/releases) is the one its author tests.
- `open58-windows.zip` for Windows PCs, the native app (also the answer if the web version failed on Windows):
  unzip it and double-click `Open58-Web.bat` (see [Windows app: quick start](#quick-start))

They are built from `main` on every push and replaced each time. Open58 uses its own app ID (`com.open58.app`), so it
can be installed alongside Kepyur. Kepyur's own signed releases are on
[its Releases page](https://github.com/gilankpam/kepyur/releases). See what changed in the [changelog](CHANGELOG.md).

On the Quest, open the channel list and settings by pinching with your left hand, palm toward you, or by
pressing the left controller's ≡ button.

## Windows app

A native Windows build that drives the adapters directly through WinUSB, with no browser and no WebUSB in the
way. **If the web version failed for you on Windows, this is the one to use.** It reaches the full 40 MS/s that
the browser cannot, and watches several adapters at once.

### Quick start

1. **Swap the driver, once per adapter.** Plug the adapter in, open [Zadig](https://zadig.akeo.ie/), choose
   Options → List All Devices, pick the adapter (e.g. "802.11ac NIC" with USB ID 2357 0115), select **WinUSB**
   and click **Replace Driver**. The adapter stops working as Wi-Fi on this PC until you swap the driver back.
2. **Download** `open58-windows.zip` from the [Releases page](https://github.com/fredericktky/Open58/releases)
   and unzip it anywhere.
3. **Double-click `Open58-Web.bat`.** It starts the receiver and opens its view in your browser. The page is
   served by the app on your own PC: the browser only shows the picture, it doesn't talk to the adapter.
4. Press **Scan** to find every pilot in the air, then press a feed's number next to a pilot in the list to watch it
   there. Know the channel already? Press **Tune** on the feed.

### Settings

**You can leave them alone.** Everything starts on Automatic, which looks at your adapters and picks for you.

**What Automatic does, and when**

| When | What happens |
|---|---|
| 1 adapter | Both antennas are combined, for the best picture |
| 2 adapters | Each feed uses its better antenna, about half the work of combining |
| 3 or more adapters | Each feed uses one antenna, the least work for the PC |
| The PC has fewer than 8 logical processors | Antennas go one step lighter than above |
| 3 or more feeds | HDZero shows 30 fps instead of 60 or 90 |
| You open one feed alone (double-click) | That feed goes back to its full frame rate |
| An RTL8812BU adapter (such as the T4U) is on a USB hub, or shares a USB controller with another adapter | Packed mode turns on for its HDZero |
| An adapter has no channel yet | It waits at half the data rate, to leave USB free for the others |
| Feeds are added or removed | The grid resizes itself |

An MT7921AU counts as one adapter here, and as two in dual mode. It receives with one antenna whatever is chosen.

**What you can set yourself**

| Setting | Where | Choices |
|---|---|---|
| Picture and performance | Settings | **Automatic**, Best picture (both antennas), Balanced (the better one), Easy on the PC (one) |
| Antennas for one feed only | Tune → Only for this feed | **As Settings**, One, Better one, Both |
| Packed mode (RTL8812BU, HDZero) | Settings → Adapters | **Automatic**, On, Off |
| Dual mode (MT7921AU, experimental) | Settings → Adapters | **Off**, On. Never turns on by itself |
| HDZero frame rate | Settings → Advanced | **Automatic**, Full, 30 fps |
| Colour filter (analog NTSC: removes rainbow colours) | Settings → Advanced | **On**, Off |
| Smooth lines (analog: softens jagged edges) | Settings → Advanced | **On**, Off |
| Low latency (about 15 ms quicker, fast motion can show a seam) | Settings → Advanced | **Off**, On |

Bold is the default. **Back to recommended settings** puts them back. **Settings → Stream with OBS** gives you the link for an
OBS Browser Source.

### Several adapters on one PC

- **Two RTL8812BU adapters can share one USB hub.** For HDZero the app then uses **packed mode**: 8-bit samples instead
  of 12-bit, half the data, both antennas kept. Tested with two T4U v3 on one 10 Gbps hub: both showed the same HDZero VTX
  at 90 fps, where the full data gave 0 to 3 fps. Runs were under 20 seconds.
- **Packed mode has a price:** it skips one of the chip's filters, so a strong pilot on a nearby channel may disturb the
  picture. With VTXs on R1 and R2 two T4Us mostly held 90 fps, but R1 broke up once for some seconds, cause not known. An adapter alone on its own USB port does without it.
- **One antenna saves processor time, not USB data:** the adapter always sends both.
- **How many?** The app takes up to 9 adapters, but no PC has been tested with that many. On a Ryzen 7 5800H four
  HDZero feeds at 30 fps, one antenna each, took 39 % of the processor with the AVX2 build (`Open58-Web-AVX2.bat`), and
  69 % at full speed. Drawing the pictures in the browser comes on top.
- **USB, roughly, per RTL8812BU adapter:** 160 MB/s for analog and for HDZero packed, 320 MB/s for HDZero unpacked. A 5 Gbps port
  carries about 400 to 450 MB/s, so plan two adapters on it, not three. Ports on the same USB controller may share more.
- **Experimental: one MT7921AU as two feeds.** Turn on **Settings → Dual mode**. The two feeds can watch channels 34 to
  46 MHz apart, such as neighbours on Raceband (R1 and R2), HDZero or analog. They share one tuner, so while one scans the
  other pauses. First run on air: both feeds decoded, next to two T4U v3.
- **On a laptop, keep the charger in.**

### More detail

- **Build it yourself:** run `scripts/build-windows.sh` (and `scripts/build-windows-avx2.sh` for the
  AVX2 build) in Git Bash (needs Docker), then
  `npm ci && npm run build` in `web/app`.
- **Run:** double-click one of the `.bat` files (close one before starting another: they all want the adapters):

  | File | What it starts | Use it when |
  |---|---|---|
  | `Open58-Web.bat` | `open58-host.exe`, the standard build, and the view of all feeds in your browser | Start here. Runs on any 64-bit Intel or AMD CPU. |
  | `Open58-Web-AVX2.bat` | `open58-host-avx2.exe`, the same app built for newer CPUs (AVX2+FMA) | Your CPU is an Intel Haswell / AMD Ryzen or newer (about 2013 on): it can decode a little faster. If it closes at once, your CPU lacks AVX2: use `Open58-Web.bat`. |
  | `Open58.bat` | A console menu around `kp_live.exe` | Scanning or watching one channel without the browser (needs ffplay). |

  Every build keeps the app off CPUs 0 and 1, where Windows runs the USB driver, so the adapter's stream is not
  starved. To compare without it, set `KEPYUR_ALL_CORES=1` before starting. `KEPYUR_NO_PACK=1` turns packed mode off
  everywhere.
- **Driver:** swap the adapter's driver for WinUSB once with [Zadig](https://zadig.akeo.ie/) (step 1 of the
  [quick start](#quick-start)).
- **Details:** [several adapters](docs/WINDOWS-MULTI-ADAPTER.md), [USB power saving](docs/WINDOWS-USB-POWER.md)
  and [performance](docs/WINDOWS-PERFORMANCE.md).

## Web version

**https://fredericktky.github.io/Open58/**: plug the adapter into your computer, click Connect, and use your
monitor as the video receiver. Works in Chrome and Edge on macOS and Linux (Firefox and Safari have no WebUSB). **On
Windows, use the [native Windows app](#windows-app)**: WebUSB fails there. It is the phone
app in a browser window: analog and HDZero (with its OSD), both antennas, the channel panel, manual tune,
Settings and the readout.

- **At the field without internet:** open the page once at home. After that it loads offline, and Chrome or
  Edge can install it as an app (the install icon in the address bar).
- **Keys:** `C` the channel list, `S` stats, `F` full screen, `Esc` closes. Move the mouse over the picture for
  Tune, Stats and Settings.
- **HDZero needs a fast enough computer** and a steady USB 3 link at 40 MS/s. If yours can't keep up, the
  picture stutters and the readout and edges say so (dropped frames, "USB link unstable"). Analog is watched at
  20 MS/s, which leaves the link twice the time.

- **Windows: use the [Windows app](#windows-app) instead.** On Windows, WebUSB keeps dropping the adapter's data
  (analog and HDZero alike), so the web version shows no picture there. The native app runs the same receiver without WebUSB.
- **Linux:** keep the `rtw88_8822bu` driver off the adapter and give your user access to it (a udev rule).
- **macOS:** nothing to set up.

## Known issues

- **Quest** (reported in Kepyur, not checked in Open58): the picture freezes for about 2.5 s once every one to
  four minutes while the app restarts the adapter. How often depends on the USB-C adapter between the headset
  and the Wi-Fi adapter, so try another one or a shorter path.
- **HDZero: some channels show small boxes (RTL8812BU adapters).** The adapter can only tune in 5 MHz steps. On a channel between two
  steps, its own centre lands inside the HDZero signal and damages a few blocks of every frame. The HDZero goggles
  are not affected.

  | | Channels |
  |---|---|
  | Clean | R2, R7, E1, F1, F2, F4, L5 |
  | Some boxes | R1, R3, R4, R5, R6, R8, L1, L2, L3, L4, L6, L7, L8 |

  Open58 cleans up part of it. For a fully clean picture, put the VTX on one of the clean channels. Or
  use an [MT7921AU adapter](#clear-hdzero-video-with-the-mt7921au), which tunes exactly and showed no boxes on R5. Details:
  [docs/HDZERO-OFF-GRID-CHANNELS.md](docs/HDZERO-OFF-GRID-CHANNELS.md).

## Building and technical notes

How it works, how to build it, and the measurements behind it are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md).

## Credits

- **[Kepyur](https://github.com/gilankpam/kepyur)** by gilankpam: the project Open58 is forked from.
- **[fpvDROID](https://github.com/Auburn/fpvDROID)** by Auburn, another fork of Kepyur. Much of the receiver is theirs:
  - **The analog Auto gain**: starts at 30 dB on a weak signal, goes up at once when it fades and down 15 dB after a
    second at the receiver's ceiling. Their
    [pull request #95](https://github.com/Auburn/fpvDROID/pull/95) and its follow-up #96
    (`native/radio/analog_gain.h`, `docs/analog-gain.md`), as upstream Kepyur took them.
  - The analog decoder's weak-signal work and comb filter, the repair of the adapter's blind spot, and the choice
    of antenna on a weak signal.
  - The HDZero decoder as it is now: its modes, the whole last row and the VTX's picture shape.
- **[Play RX](https://github.com/scerstt/PlayRX)**: fpvDROID's picture processing came from it.
- **[wifi-sdr](https://github.com/snokvist/wifi-sdr)** and **[devourer](https://github.com/OpenIPC/devourer)**: they turn
  the adapter's Wi-Fi chip into a software-defined radio, which Open58, like Kepyur, stands on.
- **[BirriaSDR](https://github.com/luigifcruz/BirriaSDR)** by Luigi Cruz and contributors (Tim Douglas, James Biederbeck,
  Wang Kang): the library that turns the MT7921AU into a software-defined radio. All of Open58's MT7921AU support is
  built on it. A copy with small changes is in `third_party/birriasdr`
  ([what was changed](third_party/birriasdr/README.open58.md)); MIT, with parts under BSD-3-Clause-Clear.
- **[BirriaSDR-research](https://github.com/Tangy-Soup/BirriaSDR-research)** by Tangy-Soup: found that the chip's Wi-Fi packet
  detector blanks the signal, and how to switch it off. That is what cleared the dashes from analog video.

## License

GPL-2.0 (wifi-sdr is GPL-2.0-only): see [LICENSE](LICENSE). The fonts and BirriaSDR, included from other projects, are
listed with their licenses in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Open58 and Kepyur are independent projects, not affiliated with or endorsed by HDZero, Divimath, TP-Link or Meta.
