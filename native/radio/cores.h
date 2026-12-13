// Which core a thread runs on. Android resets a thread's affinity whenever it moves the app between cpusets
// (seen on the vivo X200 Pro around the USB permission dialog), so a pin has to be re-applied, not set once.
#pragma once

namespace kp {

// The core with the highest cpufreq max frequency (the phone's X925), -1 if cpufreq is not readable.
// alone: whether no other core is as fast (a Quest 3S has four alike).
int fastest_core(bool *alone = nullptr);
// Pin the calling thread to `cpu` unless it already is pinned there alone. True when it changed the affinity.
bool keep_on_core(int cpu);
// The calling thread back on every core.
void any_core();
// Windows: keep the whole process (libusb's completion thread too) off logical CPUs 0 and 1, where Windows' USB
// driver finishes the adapters' transfers (its DPCs: about 30 % of each core per adapter at 40 MS/s, measured on a
// Ryzen 7 5800H with two adapters). The work moves to idle cores and 0 and 1 are left the driver's: 60 -> 30 %.
// Only with 6 or more CPUs, and not when KEPYUR_ALL_CORES is set. The CPUs left, 0 when nothing changed.
int avoid_usb_cores();

}  // namespace kp
