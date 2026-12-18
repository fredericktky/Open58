#!/usr/bin/env bash
# Windows build of the desktop tools, in Docker (scripts/windows/Dockerfile): build/windows/kp_live.exe,
# wsdr_usbmode.exe, open58-host.exe and hdz_replay.exe, single files with no DLLs. Runs from Git Bash on Windows or
# any shell with Docker.
#   scripts/build-windows.sh            build
#   scripts/build-windows.sh clean      start from an empty build directory
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT
command -v cygpath >/dev/null && SRC=$(cygpath -m "$ROOT")  # Git Bash: C:/... for docker -v
IMAGE=kepyur-windows-build
[ "${1:-}" = clean ] && rm -rf "$ROOT/build/windows"
docker build -q -t "$IMAGE" "$SRC/scripts/windows" >/dev/null
MSYS_NO_PATHCONV=1 docker run --rm -v "$SRC:/src" -w /src "$IMAGE" bash -c '
  set -e
  cmake -S native -B build/windows -G Ninja -DCMAKE_TOOLCHAIN_FILE=/src/scripts/windows/mingw.cmake \
    -DKEPYUR_RADIO=ON -DMIPS_AS=$(command -v mipsel-linux-gnu-as) >/dev/null
  ninja -C build/windows kp_live wsdr_usbmode open58-host hdz_replay'
ls -l "$ROOT/build/windows/kp_live.exe" "$ROOT/build/windows/wsdr_usbmode.exe" "$ROOT/build/windows/open58-host.exe" \
  "$ROOT/build/windows/hdz_replay.exe"
