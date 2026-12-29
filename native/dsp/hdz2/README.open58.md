# The newer HDZero decoder

fpvDROID's (github.com/Auburn/fpvDROID, GPL-2.0, commit 69af0a6 of 2026-12-28: `native/dsp/hdz`, and the headers beside it that
it reads), which grew out of kepyur's as `../hdz` did. It is here under names of its own (`hdz2`, and `fpv` for what was `kp`), so
that one program can have both. The Windows app uses this one unless Settings, Advanced,
"HDZero decoder" says otherwise; the phone, Quest and web versions have the first. `README.md` is fpvDROID's.

## What it does about broken blocks

- **Fewer come up.** The pilots' signs are known, so the channel is measured from 16 symbols where the first decoder
  averages 32 without them; what the RTL8812BU's DC filter took out of the signal is put back (not on an MT7921AU, which has
  no such filter); lost USB data is stood in for, so what follows it stays in its place.
- **Each doubtful one is judged by its neighbours** (`block_repair.h`): shown as it came if its edges join up with the blocks
  around it; else read again with its most harmful doubtful bit turned over; else kept from the picture before, four pictures
  in a row at the most.

## Changed here

- `push_gpu`: on an NVIDIA GPU (`cuda_*`, `cuda_push.inc`). The GPU does the sums, `frontend.cpp`'s rules decide on the CPU, so a
  picture is the CPU's but for a block here and there. `scripts/build-cuda-ptx.sh hdz2` builds the kernels.
- `mode.h`: 540p90 is told from its frames, without waiting for the VTX's status: the first picture after 0.05 s, not 0.2 to 0.7 s.
- The status's EVM no longer jumps to nonsense for seconds after a break in the samples.
- `taps_of`, `channel_fit`, `sequence_tables`, `sequence_by`: tables the GPU needs too.

## Tests

`native/tests/hdz2`: fpvDROID's own, one check changed (540p90 without a status packet now shows its pictures), and
`hdz_cuda_tests.cpp`, the GPU against the CPU in every mode. `hdz_compare REC.cs16` plays a recording through both decoders.

To take a newer version of fpvDROID's: copy the files, rename the namespaces, and put the changes above back (each is marked
"Open58" in the code).
