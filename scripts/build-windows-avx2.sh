#!/usr/bin/env bash
# Optional AVX2+FMA (x86-64-v3) Windows build in a separate directory (build/windows-avx2/) with distinct
# executable names (kepyur-host-avx2.exe, kp_live-avx2.exe) so it can be cross-tested against the portable SSE2
# build (build/windows/) via Kepyur-Web-AVX2.bat vs Kepyur-Web.bat.
#   scripts/build-windows-avx2.sh            build
#   scripts/build-windows-avx2.sh clean      start from an empty build directory
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT
command -v cygpath >/dev/null && SRC=$(cygpath -m "$ROOT")  # Git Bash: C:/... for docker -v
IMAGE=kepyur-windows-build
[ "${1:-}" = clean ] && rm -rf "$ROOT/build/windows-avx2"
docker build -q -t "$IMAGE" "$SRC/scripts/windows" >/dev/null
MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/src" -w /src "$IMAGE" bash -c '
  set -e
  cmake -S native -B build/windows-avx2 -G Ninja -DCMAKE_TOOLCHAIN_FILE=/src/scripts/windows/mingw.cmake \
    -DKEPYUR_RADIO=ON -DKEPYUR_ARCH=x86-64-v3 -DKEPYUR_EXE_SUFFIX=-avx2 \
    -DMIPS_AS=$(command -v mipsel-linux-gnu-as) >/dev/null
  ninja -C build/windows-avx2 kp_live wsdr_usbmode kepyur-host'
ls -l "$ROOT/build/windows-avx2/kp_live-avx2.exe" "$ROOT/build/windows-avx2/wsdr_usbmode.exe" "$ROOT/build/windows-avx2/kepyur-host-avx2.exe"
