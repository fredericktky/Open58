# Experimental macOS HDZero viewer for the Archer TX20U Plus

This standalone target feeds the existing Open58 HDZero decoder at 40 MS/s. It uses libusb and a native Cocoa window. It leaves WebUSB and the other platform builds unchanged.

## Hardware and limitations

Tested on one Apple Silicon Mac with one TP-Link Archer TX20U Plus (2357:013f, RTL8852A cut C, RFE 1). The receiver checks the USB ID, chip revision, endpoint and board type. Other board types require different initialization tables. USB 3 is required for 320 MB/s. There is no lower-rate fallback.

This is a receive-only bench experiment. Starting a stream loads a temporary receiver program into the adapter's RAM. The device may stop responding and need to be unplugged. No kernel extension, sudo, flash or eFuse programming is involved. Do not rely on this viewer for piloting.

## Build

Use a recent Apple Clang with C++20, Python 3, pkg-config, patch and libusb 1.0. The dependency fetch is explicit. Review fetch.py and ax8852a.patch first.

~~~sh
cd native/macos
make fetch
make -j4
make test
~~~

The tests use a separate executable with a mock transport and the existing synthetic HDZero transmitter. They do not open USB. Allow about 500 MB of temporary space for replay. For an offline build, pass OFFLINE=/path/to/files to make fetch with the seven pinned source files in one directory.

## Run

Connect one adapter directly to a SuperSpeed port. If an installer volume appears, eject just the TP-Link volume in Finder and leave the cable connected.

~~~sh
build/open58-tx20 --check
# Only if the adapter reports USB 2. This briefly disconnects it.
build/open58-tx20 --usb3
# Example for your own transmitter on R1 (5658 MHz)
build/open58-tx20 --tx20 5658
# For a limited run with counters on stderr
build/open58-tx20 --tx20 5658 --headless --seconds 10
~~~

Close the viewer or use Ctrl-C to stop. The headless run exits with 0 for decoded frames, 1 for no frames and 2 for an error. Replugging restores the usual startup mode.

## Signal path

The receiver tunes to the nearest 5 MHz step and passes the signed difference to the decoder. R1 uses 5660 MHz and a -2 MHz offset. Path A carries signed 12-bit I and Q in the low 24 bits of each 8-byte word. The receiver substitutes the following sample for the first sample covered by each 16 KiB transfer header. A bounded queue separates USB reads from decoding. A discontinuity resets synchronization. Counters distinguish device gaps and queue drops.

A local build showed live 720p60 video on R1. Occasional gaps and diagonal image artifacts were observed. One short capture reached 39.999 MS/s without a detected gap. Longer runs did have gaps. More devices, modes and hosts need testing.

## Credits and source

The receiver comes from [fpvforlaptap's wifi-sdr port](https://github.com/jiwanlee0502-create/fpvforlaptap/tree/93c3791ab9f0cba1915e27996086ee7f4922ef8e/third_party/wifi-sdr), GPL-2.0-only. The fetch step verifies SHA-256 digests, includes strm.S for the embedded program and applies the local receiver changes. See the [original notes and table generation sources](https://github.com/jiwanlee0502-create/fpvforlaptap/tree/93c3791ab9f0cba1915e27996086ee7f4922ef8e/third_party/wifi-sdr/tools/ax8852a) for the Linux rtw89 and rtl8852au register table origins. The USB speed switch and board type checks follow u3.py, chip.py and tbl.py in that directory. The system libusb is dynamically linked.
