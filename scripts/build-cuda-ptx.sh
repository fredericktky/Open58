#!/usr/bin/env bash
# Compiles the HDZero decoders' CUDA kernels (native/dsp/hdz, native/dsp/hdz2: cuda_kernels.cu) to the PTX the programs
# carry (cuda_kernels_ptx.h; sm_52: Maxwell and every NVIDIA GPU since).
#   scripts/build-cuda-ptx.sh            both
#   scripts/build-cuda-ptx.sh hdz2       one
# Uses nvcc if installed, else local clang++ (with NVPTX), else Docker (debian:trixie-slim + clang).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/hdz_cuda_XXXXXX")
trap 'rm -rf "$TMP"' EXIT
IMAGE=kepyur-cuda-ptx
HOST_ROOT=$ROOT
command -v cygpath >/dev/null && HOST_ROOT=$(cygpath -m "$ROOT")
CLANG=(clang++ -x cuda --cuda-device-only --cuda-gpu-arch=sm_52 -Xclang -target-feature -Xclang +ptx64 -nocudalib -nocudainc -O3 -S)

in_docker() {
  if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    docker build -q -t "$IMAGE" - <<'DOCKER' >/dev/null
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends clang python3 && rm -rf /var/lib/apt/lists/*
DOCKER
  fi
  MSYS_NO_PATHCONV=1 docker run --rm -i -v "$HOST_ROOT:/src" -w /src "$IMAGE" "$@"
}

for D in "${@:-hdz hdz2}"; do for d in $D; do
  CU=native/dsp/$d/cuda_kernels.cu PTX=$TMP/$d.ptx
  if command -v nvcc >/dev/null 2>&1; then
    (cd "$ROOT" && nvcc -ptx -arch=sm_52 -O3 "$CU" -o "$PTX")
  elif command -v clang++ >/dev/null 2>&1 && (cd "$ROOT" && "${CLANG[@]}" "$CU" -o "$PTX") 2>/dev/null; then
    :
  else
    in_docker "${CLANG[@]}" "$CU" -o - >"$PTX"
  fi
  # as bytes, for a header: without the compiler's comments
  { grep -v '^[[:space:]]*//' "$PTX" | grep -v '^[[:space:]]*$'; } >"$PTX.short"
  {
    echo "// Auto-generated from $CU via scripts/build-cuda-ptx.sh."
    echo "// Do not edit by hand; edit cuda_kernels.cu and re-run scripts/build-cuda-ptx.sh."
    printf '#pragma once\n\nnamespace %s::cuda {\n\ninline constexpr const char kHdzCudaPtx[] = {\n' "$d"
    od -An -v -td1 -w24 "$PTX.short" | sed -E 's/^ +/  /; s/ +$//; s/([0-9]) +/\1,/g; s/$/,/'
    printf '  0\n};\n\n}  // namespace %s::cuda\n' "$d"
  } >"$ROOT/native/dsp/$d/cuda_kernels_ptx.h"
  echo "Generated native/dsp/$d/cuda_kernels_ptx.h ($(wc -c <"$PTX.short") bytes of PTX)"
done; done
