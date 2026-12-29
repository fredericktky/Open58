# Open58

**Watch FPV video on your Windows PC, phone or Meta Quest, analog and HDZero, with a USB Wi-Fi adapter.** No goggles and
no receiver module: plug in the adapter, press Scan, pick a pilot.

Jump to: [Windows](#windows-app) · [Android](#android-phone) · [Quest](#meta-quest) · [Mac and Linux](#mac-and-linux) ·
[Adapters](#supported-wi-fi-adapters) · [It doesn't work](#it-doesnt-work)

- Finds analog (NTSC, PAL) and HDZero in one scan, and shows the pilot's OSD.
- On Windows, several pilots side by side, with [OBS](#use-it) output. An NVIDIA card [takes the HDZero work off the processor](#nvidia-graphics-cards).
- Uses the adapter's two antennas for a steadier picture.

## Clear HDZero video with the MT7921AU

| RTL8812BU (T4U) | MT7921AU |
|---|---|
| ![HDZero on R5 with an RTL8812BU: small grey, white and coloured boxes all over the picture](docs/hdzero-r5-rtl8812bu.jpg) | ![The same moment with an MT7921AU: a clean picture, no boxes](docs/hdzero-r5-mt7921au.jpg) |

*One HDZero VTX on R5, received by both adapters at the same time.*

The RTL8812BU cannot tune exactly to most HDZero channels, which leaves small boxes in the picture. The MT7921AU can. It
needs the Windows app. Got an RTL8812BU? Use one of the [clean channels](#it-doesnt-work). The Windows app now also repairs most
of these boxes itself, with fpvDROID's newer HDZero decoder; the pictures above are from before that.

## Supported Wi-Fi adapters

| Adapter | USB ID | Status |
|---|---|---|
| **MediaTek MT7921AU** | `0e8d:7961` | **Best for HDZero.** Tested on Windows |
| TP-Link Archer T4U v3 | `2357:0115` | Tested |
| TP-Link Archer T3U | `2357:012d` | Tested |
| TP-Link Archer T3U Plus | `2357:0138` | Tested |
| COMFAST MT7921AU | `3574:6211` | Should work, untested |
| Other RTL8812BU adapters | `0bda:b812` | Should work, untested |

Use a USB 3 port. Another adapter? [Open an issue](https://github.com/fredericktky/Open58/issues) with its name and USB ID.

## Windows app

For Windows 10 and 11, 64-bit.

### Start it

1. **Change the adapter's driver** (once per adapter).
   1. Plug the adapter into a USB 3 port and open [Zadig](https://zadig.akeo.ie/).
   2. Choose **Options → List All Devices**.
   3. Pick your adapter in the list. Check that its USB ID is in the table above.
   4. Choose **WinUSB** and press **Replace Driver**. The adapter no longer works as Wi-Fi on this PC until you change
      the driver back.
2. **Download** `open58-windows.zip` from [Releases](https://github.com/fredericktky/Open58/releases) and unzip it.
3. **Double-click `Open58-Web.bat`.** The app opens in your browser. Keep the black window open while you use it.

On a PC from about 2013 or later, `Open58-Web-AVX2.bat` is lighter on the processor. If it closes at once, use
`Open58-Web.bat`.

### Use it

**One adapter shows one pilot.** Each adapter you plug in adds a screen: two adapters, two pilots side by side.

![Two adapters, two screens, and the list of pilots found on the right](docs/ui-main.jpg)

1. Press **Scan** at the top. The list of **Pilots found** opens on the right.
2. Choose who to watch:
   - **One adapter:** press **Watch** next to a pilot. Press it next to another to switch.
   - **Several adapters:** press **Show all** to put a pilot on each screen, the strongest first. Or press **Screen 1**,
     **Screen 2** and so on next to a pilot to choose the screen yourself. A lit button shows where that pilot is now.

| On each screen | What it is |
|---|---|
| `R1 · 5658` | The channel and its frequency in MHz |
| `HDZ` or `ANA` | HDZero or analog |
| The blue bars | Signal strength, up to 4 |
| **Scan** | Looks for pilots with this adapter |
| **Tune** | Picks a channel by hand |
| **Solo** | Shows this screen alone. Double-clicking the picture does the same |
| **×** | Takes the screen away. **Settings → Look again** brings it back |

| At the top | What it does |
|---|---|
| **Scan** | Looks for every pilot in the air |
| **Spectrum** | Shows how busy each part of the 5.8 GHz band is. Click a frequency to mark it, then press the tune button to watch it |
| **Pilots found** | Opens the list from the last scan |
| **Settings** | See below |
| **Full screen** | Hides everything but the video |

**Tune: when you know the channel.** Choose **Analog** or **HDZero**, then press the channel. Greyed-out channels are not used by
HDZero. For any other frequency, type it in MHz and press **Go**.

![The Tune window: Analog or HDZero, and a grid of channels](docs/ui-tune.jpg)

**Settings: you can leave them on Automatic.** The blue line says what is in use now.

![The Settings panel, from top to bottom](docs/ui-settings.jpg)

| Setting | Change it when |
|---|---|
| **Picture and performance** | Automatic gives 1 adapter the best picture, 2 a balance, and 3 or more the lightest load. Choose **Easy on the PC** if the video stutters |
| **Look again** | You plugged in another adapter |
| **Packed mode** (T4U and other RTL8812BU) | Leave it on Automatic. It lets two adapters share a USB hub |
| **Dual mode** (MT7921AU) | You want two screens from one adapter, on neighbouring channels such as R1 and R2. Experimental |
| **Stream with OBS** | Press **Get the link** and paste it into an OBS Browser Source |
| **Advanced** | You want to fine-tune. **Back to recommended settings** undoes everything |

**Keys:** `1` to `9` one screen, `G` all screens, `F` full screen, `S` stats, `A` spectrum, `Esc` closes.

*The pictures show example data.*

Every setting, how many adapters a PC can take, and building it yourself: [Windows app details](docs/WINDOWS-APP.md).

### NVIDIA graphics cards

**Got an NVIDIA card? Open58 uses it by itself for HDZero.** There is nothing to install or turn on: a **CUDA** badge at the top
of the app says it is in use. Without one, HDZero still works, on the processor.

| HDZero at 90 fps | On the processor | With an NVIDIA card |
|---|---|---|
| Decoding one screen | about half a core | about a seventh of a core |
| Three screens or more, on Automatic | 30 fps | Full frame rate |

- **Tested on one card,** an RTX 3050 Laptop: four live screens from three adapters at 88 to 90 fps. Any card from the GeForce
  GTX 900 series on should work.
- **Six screens** ran at 84 to 87 fps with simulated adapters. Six real ones have not been tried.
- Analog video is still decoded on the processor.
- To turn it off, start `open58-host.exe --no-cuda`.

How it works and all measurements: [performance](docs/WINDOWS-PERFORMANCE.md#gpu-acceleration-nvidia-cuda).

## Android phone

Android 10 or newer, 64-bit, with a USB-C OTG adapter.

1. Download `open58-android.apk` from [Releases](https://github.com/fredericktky/Open58/releases) and install it.
2. Plug in the adapter and allow USB access.
3. Press **Scan** and pick a pilot.

## Meta Quest

Quest 3 and 3S. Only tested by Kepyur's author: I don't have a Quest, so I can't fix what breaks there.

1. Turn on developer mode and sideload `open58-quest.apk` from [Releases](https://github.com/fredericktky/Open58/releases).
2. Plug in the adapter and start the app.
3. Open the channel list and settings by pinching with your left hand, palm toward you, or with the left controller's ≡
   button.

## Mac and Linux

1. Plug in the adapter and open **https://fredericktky.github.io/Open58/** in Chrome or Edge.
2. Click **Connect**, then **Scan**, and pick a pilot.

Open the page once at home and it also works offline. On Linux, keep the `rtw88_8822bu` driver off the adapter and give your
user access to it (a udev rule). The MT7921AU does not work here, and on Windows this page does not work: use the
[Windows app](#windows-app).

## It doesn't work

| Problem | Try this |
|---|---|
| No adapter found | Do the Zadig step for this adapter, then **Settings → Look again** |
| "In use" or "permission denied" | Close other Open58 windows. Then check the driver in Zadig |
| Picture stutters or freezes | Use a USB 3 port, keep a laptop on its charger, and [turn off USB power saving](docs/WINDOWS-USB-POWER.md) |
| The PC is too slow | Use `Open58-Web-AVX2.bat`, or **Settings → Easy on the PC**. For HDZero, an [NVIDIA card](#nvidia-graphics-cards) helps a lot |
| Small boxes on HDZero (RTL8812BU) | Put the VTX on R2, R7, E1, F1, F2, F4 or L5, or use an MT7921AU ([why](docs/HDZERO-OFF-GRID-CHANNELS.md)) |
| Quest: picture freezes 2.5 s every few minutes | Try another USB-C adapter, or a shorter cable |

## More

- [Windows app details](docs/WINDOWS-APP.md) · [performance](docs/WINDOWS-PERFORMANCE.md) ·
  [several adapters](docs/WINDOWS-MULTI-ADAPTER.md)
- [How it works and how to build it](docs/DEVELOPMENT.md) · [Changelog](CHANGELOG.md)

## Credits

Open58 is a fork of **[Kepyur](https://github.com/gilankpam/kepyur)** by gilankpam. It also stands on:

- **[fpvDROID](https://github.com/Auburn/fpvDROID)** by Auburn: much of the receiver, including the analog Auto gain
  ([#95](https://github.com/Auburn/fpvDROID/pull/95)), weak-signal work and both HDZero decoders. The newer one, which repairs
  broken blocks, is what the Windows app uses ([our changes](native/dsp/hdz2/README.open58.md)). One of its rules is by
  [apoorv1in](https://github.com/apoorv1in/fpvDROID).
- **[Play RX](https://github.com/scerstt/PlayRX)**: fpvDROID's picture processing came from it.
- **[wifi-sdr](https://github.com/snokvist/wifi-sdr)** and **[devourer](https://github.com/OpenIPC/devourer)**: they turn the
  RTL8812BU into a radio receiver.
- **[BirriaSDR](https://github.com/luigifcruz/BirriaSDR)** by Luigi Cruz and contributors (Tim Douglas, James Biederbeck,
  Wang Kang): the same for the MT7921AU ([our changes](third_party/birriasdr/README.open58.md)).
- **[BirriaSDR-research](https://github.com/Tangy-Soup/BirriaSDR-research)** by Tangy-Soup: how to stop that chip blanking
  the signal.

## License

GPL-2.0 (wifi-sdr is GPL-2.0-only): see [LICENSE](LICENSE). The fonts and BirriaSDR, included from other projects, are
listed with their licenses in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Open58 and Kepyur are independent projects, not affiliated with or endorsed by HDZero, Divimath, TP-Link or Meta.
