# HDZero on channels off the 5 MHz grid

Measured 2026-12-13 on the Windows build, with an RTL8812BU (T4U v3) adapter, one antenna, and a real VTX in 540p90.

## Status (open issue)

Open on the 8812BU: on the 13 HDZero channels off the 5 MHz grid, Kepyur shows blocky "boxes" that the goggles do
not. The cause is the adapter's DC point inside the signal. DC removal is in, and fixes most of it. The rest, the
carriers right next to the DC point, cannot be removed: the adapter cannot tune between 5 MHz steps (tried, below).
Block hiding is built and cuts the remaining boxes roughly in half ("Block hiding" below). Workaround: put the VTX on R2, R7, E1, F1,
F2, F4 or L5.

An MT7921AU adapter (added 2026-12-26) tunes to the exact frequency, so it should not have this problem on any channel.
Confirmed on R5 on 2026-12-28: one VTX received by both adapters at once, boxes on the 8812BU and none on the MT7921AU
([pictures](../README.md#clear-hdzero-video-with-the-mt7921au)). The other channels have not been compared yet.

## The problem

On R1 (5658 MHz), Kepyur's picture had blocky "boxes" while the HDZero goggles on the same VTX were clean.

The adapter's synthesizer tunes only in 5 MHz steps (`freq = 5000 + 5 * chan`, wifi-sdr `Receiver::channel_for`).
A channel that is not on that grid is received off-centre: R1 is tuned at 5660 MHz and sits 2 MHz below the adapter's
centre (the recording's `shift_hz` is -2000000). The adapter leaks a DC offset at its own centre, so the DC lands
inside the HDZero signal, on a picture-data carrier. On a channel that is on the grid (R2) the DC falls in the
signal's empty centre and does no harm. That is why the goggles, which tune exactly, never show this.

## Measurements

Recordings: `rec/hdz-20261213-120838.cs16` (auto gain), `-121053` (gain 12), `-123350` (after the fix, live). All
are R1 at 40 MS/s with `shift_hz` -2 MHz. The clean reference is `rec/vtx-540p90.cs16` (R2, shift 0).

- The DC offset is about 330 LSB on path A, about 15 dB over one carrier. It is steady: from one block of 4096
  samples to the next it changes by about as much as the signal noise alone would.
- Error per carrier (a decoder copy that logs per-carrier and per-symbol error): every carrier is at about
  -20 dB except carrier +73, which was at **+14.7 dB**. Carrier +73 sits exactly on the DC, at 1.925 MHz.
- After DC removal, carriers 69 to 75 are still at -10 to -15 dB. This is a narrow dip in the adapter's response
  around 0 Hz, about ±50 kHz wide in the recording's spectrum. wifi-sdr `notes/cu-custom-code.md` notes centre
  dips on these chips. The dip lies between the scattered pilots at 68 and 76, so the equalizer cannot see it.
- A blind per-carrier gain and phase correction on those carriers (power and fourth-power phase) gained only 1 to
  3 dB, so what is left is noise, not a fixed distortion. A decision-directed correction diverged. Neither is in
  the code.

| | Before the fix | With the fix |
|---|---|---|
| R1 auto gain, EVM (replay) | -16.9 dB | -22.0 dB |
| R1 auto gain, frames dropped (replay) | 42 | 27 |
| R1 live, frames dropped per second after lock | about 17 | about 10 |
| R2 reference, EVM | -24.2 dB | -24.9 dB |

About 24 of the dropped frames in each replay come from the start, while the decoder settles on the mode.

## The fix in the code

`Resampler::remove_dc()` now runs with one antenna too. Before, it ran only with two. The change is in
`native/dsp/hdz/frontend.cpp`, `native/radio/watch_hdz.cpp` and `native/tools/hdz_queue.cpp`, with the reason in
`resample.h`. `tests/hdz_unit.cpp` applies it to the resamplers it compares against `push`, and push,
push_resampled and push_sync still give identical frames. It costs about 4 % of the decode time.

## Which channels are affected

These are the 20 HDZero channels (`kHdzChannels`), with the adapter tuned to the nearest 5 MHz step:

| Where the DC lands | Channels |
|---|---|
| In the empty centre (clean) | R2, R7, E1, F1, F2, F4, L5 |
| 2 MHz from the centre (about carrier ±76) | R1, R3, R6, R8, L1, L4, L6 |
| 1 MHz from the centre (about carrier ±38) | R4, R5, L2, L3, L7, L8 |

Only R1 and R2 were measured. The other rows are worked out from the tuning rule.

## What is left, and the options

Boxes remain on off-grid channels, fewer than before. Every picture unit is coded on its own, with no error
correction, so each wrong cell on the weak carriers next to the DC spoils one block.

1. **Use an on-grid channel**: R2 or R7 (raceband), or E1, F1, F2, F4, L5. No code change. This is the cleanest
   option.
2. **Two antennas** (`--antennas 2`): combining both receive paths gives about +3 dB on every carrier, the weak ones
   included. No code change, but not measured yet.
3. **Hide damaged blocks**: built (2026-12-13). See "Block hiding" below.
4. **Tune off the grid**: tried, not found (see "Fine tuning: what was tried" below).
5. Not possible: moving the DC outside the signal. At 40 MS/s the 27 MHz signal can sit no more than about 6.5 MHz
   off centre, and it is about 23 MHz wide. Choosing the other neighbouring 5 MHz step only moves the DC to
   another data carrier.

Separately, the live view drops more frames than a replay of the same recording (about 10 per second, against
about 1 per second). Nothing is lost in the queues (USB, front end, equalizer). The suspect is the debug recording
itself, which writes 160 MB/s during the watch. This has not been confirmed.

## Block hiding

Built on 2026-12-13. It is in effect only when the DC point falls on a data carrier, so off-grid channels only.

Off by default since 2026-12-29: the user finds the picture better without it. Switchable at once without a new watch:
- the app: Settings, "Hide broken blocks";
- the host page: Settings, Advanced, "Hide broken blocks";
- commands: `hide 0|1` (kepyur-host, web) and `Radio::set_hide_blocks`;
- `kp_live --hide`, `hdz_replay --no-hide`.

With it off, the output is byte-identical to the decoder before block hiding. Android has no toggle: there it is
always off.

- **Front end** (`frontend.cpp` `take_cells`): each symbol carries the carrier the input's 0 Hz falls on
  (`EqIn::dc_k`). A cell is marked `kUnsure` (bit 7 of its byte, `frontend.h`) when it is on a carrier within 3.5 of
  that point and its decision was within 0.12 of a boundary (`UNSURE_W`, `UNSURE_MARGIN`). Nothing is marked when the
  point is within 6 carriers of the band's centre, which covers every on-grid channel. Every other reader of the
  cells takes bits 0-3 only. `hdz_replay --bits` and the stream test mask the flag off.
- **Block decoder** (`blocks.cpp` `hide_units`): about 260 of the 3015 units in a 540p90 frame (8.6 %) hold an
  unsure cell every frame. Those units sit at fixed places on a regular grid (the carriers map to the same units
  every frame). Most of those cells are right, so hiding every flagged unit froze or smeared 8.6 % of the picture.
  Instead, a flagged unit is hidden only when it looks wrong. The test is the mean colour step across each 8-pixel
  block's edges, against the median of the row's unflagged units. A unit is hidden above 2.5 times that median,
  and only above 30 (`HIDE_K`, `HIDE_MIN`). A wrong cell spoils its whole unit, because a block's lengths are in
  its first cells, so its edges do not meet its neighbours'.
- **What replaces a hidden unit**: the previous frame's pixels there, if their edges fit the new neighbours. The
  radio and `Decoder` keep one picture buffer from frame to frame. Otherwise each line is filled with a straight
  blend from the pixel on its left to the one on its right.
- **Results** on `hdz-20261213-123350` (R1, 540p90), frames 60 and 95:
  - Most bright and coloured boxes are gone, about half the remaining boxes in all.
  - Boxes left: flat dark or grey blocks whose edges are close to their neighbours'. The edge test does not catch
    them.
  - Side effect: an occasional faint smear where a unit was filled.
  - The R2 reference recording decodes byte-identical to before. Cost: one extra pass over the pixels of rows
    that hold flagged units.
- **Ideas not done**:
  - Use the unsure-cell count per unit: a unit with several unsure cells is very likely wrong.
  - Keep a per-unit history: a unit that changes a lot while its neighbours don't.
  - Re-decode a unit with its unsure cells' second-best decisions, and keep whichever one fits its edges.

## Fine tuning: what was tried

`native/tools/kp_rfprobe.cpp` tunes the adapter across 20 MHz channels (default 130-136, 5650-5680 MHz) and dumps
RF registers 0x00-0xff on paths A and B. Between 5 MHz steps, path A changes:

| RF | 5650 | 5655 | 5660 | 5665 | 5670 | 5675 | 5680 |
|---|---|---|---|---|---|---|---|
| 0x18 (channel word) | 30d82 | 30d83 | 30d84 | 30d85 | 30d86 | 30d87 | 30d88 |
| 0xc6 (divider, whole part) | 40262 | 40264 | 40265 | 40266 | 40267 | 40269 | 4026a |
| 0xc7 (divider, 20-bit fraction) | aaaaa | 00000 | 55554 | aaaa9 | ffffe | 55553 | aaaa8 |
| 0xb2 | 2258a | 2258b | 2258d | 2258e | 2258f | 22591 | 22592 |

0xbe (VCO band), 0xc8 (calibration result) and 0xf2 change too. Path B shows only 0x18 and 0xf2: one synthesizer
serves both paths. The synthesizer is fractional-N: 5 MHz adds 1 1/3 to the divider (one unit is 3.75 MHz, the
fraction about 3.6 Hz), so the hardware itself could land between the steps.

But 0xc6 and 0xc7 are results the chip computes from RF18, not inputs. Written through the 3-wire LSSI port (BB
0xC90, as devourer writes RF18) for 5658 MHz (0xc6 = 40264, 0xc7 = ccccd), they read back unchanged, with the RTK
loop on and with it off (RF 0xc4 = 01402, as devourer's LC calibration does). On air, with a temporary hook doing
those writes after each tune (removed again), an analog VTX on R1 sat at the same place in the spectrum with and
without them: power-weighted centre -1.82 and -1.85 MHz from the 5660 MHz centre. RF18's channel byte remains the
only tuning input found.

Bit search (`kp_rfprobe --search --from A --to B`, tuned to channel 132), over the whole RF space 0x01-0xff on path
A (0x18 itself excluded). For every bit of every register: flip it, write a new fraction to 0xc7, read the divider;
then flip it again, re-latch RF18 (another channel byte, then the right one) and read the divider again; then put
the bit back. Results:

- No bit makes 0xc7 keep a written value, so there is no manual divider mode in the RF registers.
- The divider moves only with 0xbe bits 15-17 (1 to 4 counts, about 4 to 15 Hz) and 0xbe bits 18-19 (VCO band:
  off-lock), plus 0x7f bit 5 (the low byte reads 00: about 300 Hz at most, likely only the readback).
- 0xbc bits 16-17 change what the top bits of 0xc6 read: a readback select. 0xb8 bit 19 is the read-error debug
  toggle.
- Registers that take a written value: 01 08 1b 30 33 3d-3f 53 54 59 5a 5d 63 65 6e 6f 80-8f 9e 9f b0 b1 b3-b8 ba
  bc-c3 cb ce cf d2 dd-df ed-ef.

So the 8812BU's LO moves only in 5 MHz steps. The crystal trim (the 40 MHz reference's load capacitance) shifts it
by parts per million, a few hundred kHz at most at 5.7 GHz, so it cannot reach 1 or 2 MHz either.

Note: kp_live needs `--auto-usb3` (the debug script passes it). At USB 2 the adapter streams 5 MS/s, so a watch at
40 MS/s gets no samples and sees no signal.

## Capturing a new case

```
powershell -ExecutionPolicy Bypass -File scripts\windows\hdz-debug.ps1 -Mhz 5658 -Seconds 4 [-Antennas 2] [-Gain 12]
```

This records the IQ to `rec\`, logs the live status, decodes the recording again with `hdz_replay`, and writes a
lossless video of the decoded frames to `logs\`.
