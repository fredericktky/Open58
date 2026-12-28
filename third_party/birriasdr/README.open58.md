# BirriaSDR, as Open58 uses it

The library part (`src/`, `include/`, `firmware/`) of [BirriaSDR](https://github.com/luigifcruz/BirriaSDR) at commit
`3b227724d7a8ea9f447248b45ce8c586f818ed5f`: raw IQ from MediaTek MT7921AU USB adapters. MIT, with parts BSD-3-Clause-Clear
(`LICENSE`, `LICENSES/`, `NOTICE`). It loads its own small program into the chip's RAM and writes nothing to flash or
eFuse.

Changed here, each marked "Open58" in the code:

- `src/usb.c`: no lock file (WinUSB opens are exclusive), and register `0x74011890` through the ordinary register
  requests, because WinUSB refuses the special ones for that address.
- `src/chips/mt7921_boot.c`: the start-up nonce from `rand_s`, not `/dev/urandom`.
- `src/chips/mt7921_gain.c`, `mt7921_filter.c`, `src/internal.h`: what a killed program left in the chip (its forced gain,
  its rate's filter) is cleared at the next start. Upstream refuses the chip until it is unplugged.
- `src/chips/mt7921_capture.c`: the chip's Wi-Fi packet detector off. It blanked the samples for up to 1.2 us at a time
  (dashes and streaks in analog video). The two settings are from
  [BirriaSDR-research](https://github.com/Tangy-Soup/BirriaSDR-research).
- USB packets of 16256 bytes, not 8192, and the ring in the chip cut to a whole number of them (`firmware/iq_stream.S`,
  `src/chips/mt7921_image.h` assembled from it, `mt7921_capture.c`, `src/internal.h`, `stream.c`, `device.c`): at 80 MS/s the
  smaller ones were about 1 % too slow, with a gap 10 times a second.
- `birriasdr_open_fd` (`include/birriasdr.h`, `src/device.c`, `src/usb.c`): a device Android has already opened.
- `src/usb_stream.c`: the USB event thread at the highest priority, on Windows and Android.

Used by `native/radio/mt7921_rx.cpp`, built by `native/CMakeLists.txt`.
