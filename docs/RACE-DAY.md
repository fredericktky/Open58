# Race day with Open58 (Windows)

One laptop shows the pilots, records them, times the race or follows a RotorHazard timer, and feeds the TV. OBS is not needed.

**Tested so far with simulated adapters (recorded HDZero signals) and RotorHazard 4.5.2 with simulated timing only.** Not yet
at a real event, not with a real timer, and not yet with several real adapters recording at once.

## Set up

1. Start `Open58-Web.bat` and open the **Race** panel (`R`).
2. **Setup → Video:** analog or HDZero. **Setup → Timing:** by hand, or RotorHazard.
3. **TV → Open the TV window.** Drag it to the TV (Windows set to *Extend*, not *Duplicate*) and press `F` there.
4. If the laptop gets short of breath, press **OBS only** at the top: it stops drawing the feeds on the laptop, while the TV and the
   recordings go on.

Leave the charger in, and keep the laptop's Open58 tab open: it runs the race. If it is loaded again by accident, the race and its
recording go on.

## Timing by hand

Type the pilots and their channels, or paste a **heat list**, one heat a line:

```
Heat 1: Ann R1, Bob R3, Cat R6, Dee R7
Heat 2: Eve R1, Fay R3
```

**Start race** counts down and starts the clock. Mark laps with the number keys `1` to `8` or the Lap buttons. The first pass is the start
gate, unless Setup says that the race starts there. These are hand times, good for a small meetup, not for official results.

## With RotorHazard

**Setup → RotorHazard:** its address, port (5000) and admin login. The login is needed to start and stop races from here; it is not saved,
so type it once per start of the page. RotorHazard stays the official record: make pilots, heats and corrections there.

Choosing a heat tunes each adapter to its pilot. The names, clock, laps and positions come from the timer. If the connection drops,
Open58 connects again by itself, and the timer goes on timing.

The seats are given to the adapters in order; choose another one next to the pilot's channel.

## Recordings

Every race is recorded from the start countdown until 4 seconds after its end (Setup → Record every race), or press **Record now**. They are
in `Videos\Open58`, a folder per race with one MP4 per pilot. The HDZero OSD is kept beside the video, so it can be shown or left out.

In **Recordings**: all pilots side by side in step, slow motion, single frames (`,` and `.`), jumps to any lap, and **Save clip**, which makes one
video with names, OSD and race clock. During a race, click a lap in the Race panel to see it again.

- A file stays playable if the laptop dies in the middle.
- About 0.6 GB for a 3 minute race with 4 HDZero pilots at *Normal*. Recording stops by itself under 400 MB free.
- Deleting moves a recording to the Recycle Bin.
- The picture is encoded by the graphics chip. If it cannot keep up, the recording loses frames, not the live picture.
- There is no sound.

## The TV

*Automatic* shows the next heat, the live race, then the results. Standings and Break are a click away. **Replay** shows the last 10 seconds at
half speed, of everyone or one pilot, while a recording is going on.

**Results on phones** opens a page for phones on the same Wi-Fi. It is off until you turn it on, and it can only be looked at: it has
no controls, no video and no recordings.

## Live streaming

**TV → Live stream** sends the TV window to YouTube, Twitch or another RTMP server. It needs ffmpeg (`winget install Gyan.FFmpeg`) and the
stream key, which is not saved. While it runs, other programs on the laptop could read the key from ffmpeg's command line.

## For developers

- `native/race/`: the recorder (`recorder.cpp`, Media Foundation), the recordings on disk (`rec_store.cpp`), the message board between the pages
  (`race_bus.h`), the RotorHazard connection (`rh_client.cpp`) and the RTMP output (`stream_out.cpp`). The host's own part is in `tools/kepyur_host.cpp`.
- `web/app/src/lib/director.svelte.js` runs the race; `race/TvView.svelte` and `race/ResultsView.svelte` only draw what it publishes.
- **Without hardware:** build `open58-host-sim` and set `KP_SIM_FILE` (a `.cs16` recording), `KP_SIM_CENTRE` and `KP_SIM_ADAPTERS`. RotorHazard runs on a
  PC with simulated timers: `python server.py --mock-nodes 4`. A new RotorHazard accepts any login until its first restart.
- `kp_race_tests` checks the parts that need no radio; `kp_race_tests DIR` also records four feeds into DIR through the real encoder.
