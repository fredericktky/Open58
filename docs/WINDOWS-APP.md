# Windows app: settings and details

The short guide is in the [README](../README.md#windows-app). This page has the rest.

## Settings

**You can leave them alone.** Everything starts on Automatic, which looks at your adapters and picks for you.

**What Automatic does, and when**

| When | What happens |
|---|---|
| 1 adapter | Both antennas are combined, for the best picture |
| 2 adapters | Each screen uses its better antenna, about half the work of combining |
| 3 or more adapters | Each screen uses one antenna, the least work for the PC |
| The PC has fewer than 8 logical processors | Antennas go one step lighter than above |
| 3 or more screens | HDZero shows 30 fps instead of 60 or 90, except with an NVIDIA graphics card |
| You open one screen alone (double-click) | That screen goes back to its full frame rate |
| An RTL8812BU adapter (such as the T4U) is on a USB hub, or shares a USB controller with another adapter | Packed mode turns on for its HDZero |
| An adapter has no channel yet | It waits at half the data rate, to leave USB free for the others |
| Screens are added or removed | The grid resizes itself |

An MT7921AU counts as one adapter here, and as two in dual mode. It receives with one antenna whatever is chosen.

**What you can set yourself**

| Setting | Where | Choices |
|---|---|---|
| Picture and performance | Settings | **Automatic**, Best picture (both antennas), Balanced (the better one), Easy on the PC (one) |
| Antennas for one screen only | Tune → Only for this screen | **As Settings**, One, Better one, Both |
| Packed mode (RTL8812BU, HDZero) | Settings → Adapters | **Automatic**, On, Off |
| Dual mode (MT7921AU, experimental) | Settings → Adapters | **Off**, On. Never turns on by itself |
| HDZero decoder (the newer one shows far fewer broken boxes; Side by side gives it to every second screen, to compare) | Settings → Advanced | **fpvDROID (newer)**, Open58, Side by side |
| HDZero frame rate | Settings → Advanced | **Automatic**, Full, 30 fps |
| Colour filter (analog NTSC: removes rainbow colours) | Settings → Advanced | **On**, Off |
| Smooth lines (analog: softens jagged edges) | Settings → Advanced | **On**, Off |
| Low latency (about 15 ms quicker, fast motion can show a seam) | Settings → Advanced | **Off**, On |

Bold is the default. **Back to recommended settings** puts them back. **Settings → Stream with OBS** gives you the link for an
OBS Browser Source.

## Several adapters on one PC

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
- **Experimental: one MT7921AU as two screens.** Turn on **Settings → Dual mode**. The two can watch channels 34 to
  46 MHz apart, such as neighbours on Raceband (R1 and R2), HDZero or analog. They share one tuner, so while one scans the
  other pauses. First run on air: both feeds decoded, next to two T4U v3.
- **On a laptop, keep the charger in.**

## MT7921AU notes

This is the adapter to get for HDZero: [see the comparison](../README.md#clear-hdzero-video-with-the-mt7921au).

- It needs a USB 3 port; it does not stream at USB 2. On a phone that means a USB-C port with USB 3.
- On Windows it needs the WinUSB driver, like the others ([quick start](../README.md#windows-app)).
- It works in the Windows app, not in the web version: a browser cannot send the USB requests this chip needs. The
  Android and Quest apps have the code for it, but have not been run with one.
- Open58 receives with one of its antennas for now. The RTL8812BU adapters use both.
- On a laptop, keep the charger in. On battery, the laptop it was tested on paused USB for 5 ms every few seconds, longer
  than this chip can hold.

## Launchers, options and building

- **Build it yourself:** run `scripts/build-windows.sh` (and `scripts/build-windows-avx2.sh` for the
  AVX2 build) in Git Bash (needs Docker), then
  `npm ci && npm run build` in `web/app`.
- **Run:** double-click one of the `.bat` files (close one before starting another: they all want the adapters):

  | File | What it starts | Use it when |
  |---|---|---|
  | `Open58-Web.bat` | `open58-host.exe`, the standard build, and the view of all screens in your browser | Start here. Runs on any 64-bit Intel or AMD CPU. |
  | `Open58-Web-AVX2.bat` | `open58-host-avx2.exe`, the same app built for newer CPUs (AVX2+FMA) | Your CPU is an Intel Haswell / AMD Ryzen or newer (about 2013 on): it can decode a little faster. If it closes at once, your CPU lacks AVX2: use `Open58-Web.bat`. |
  | `Open58.bat` | A console menu around `kp_live.exe` | Scanning or watching one channel without the browser (needs ffplay). |

  Every build keeps the app off CPUs 0 and 1, where Windows runs the USB driver, so the adapter's stream is not
  starved. To compare without it, set `KEPYUR_ALL_CORES=1` before starting. `KEPYUR_NO_PACK=1` turns packed mode off
  everywhere.
- **Driver:** swap the adapter's driver for WinUSB once with [Zadig](https://zadig.akeo.ie/) (step 1 of the
  [quick start](../README.md#windows-app)).
- **Details:** [several adapters](WINDOWS-MULTI-ADAPTER.md), [USB power saving](WINDOWS-USB-POWER.md)
  and [performance](WINDOWS-PERFORMANCE.md).
