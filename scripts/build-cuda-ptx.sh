#!/usr/bin/env bash
# Compiles native/dsp/hdz/cuda_kernels.cu -> native/dsp/hdz/cuda_kernels_ptx.h (sm_52 PTX, universal Maxwell..Blackwell).
# Uses nvcc if installed, else local clang++ (with NVPTX), else Docker (debian:trixie-slim + clang).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC_CU="$ROOT/native/dsp/hdz/cuda_kernels.cu"
OUT_H="$ROOT/native/dsp/hdz/cuda_kernels_ptx.h"
TMP_PTX=$(mktemp "${TMPDIR:-/tmp}/hdz_cuda_XXXXXX.ptx")
trap 'rm -f "$TMP_PTX"' EXIT

if command -v nvcc >/dev/null 2>&1; then
  nvcc -ptx -arch=sm_52 -O3 "$SRC_CU" -o "$TMP_PTX"
elif command -v clang++ >/dev/null 2>&1 && clang++ -x cuda --cuda-device-only --cuda-gpu-arch=sm_52 \
    -Xclang -target-feature -Xclang +ptx64 -nocudalib -nocudainc -O3 -S "$SRC_CU" -o "$TMP_PTX" 2>/dev/null; then
  :
else
  HOST_ROOT=$ROOT
  command -v cygpath >/dev/null && HOST_ROOT=$(cygpath -m "$ROOT")
  IMAGE=kepyur-cuda-ptx
  if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    docker build -q -t "$IMAGE" - <<'EOF' >/dev/null
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends clang python3 && rm -rf /var/lib/apt/lists/*
EOF
  fi
  MSYS_NO_PATHCONV=1 docker run --rm -v "$HOST_ROOT:/src" -w /src "$IMAGE" \
    clang++ -x cuda --cuda-device-only --cuda-gpu-arch=sm_52 -Xclang -target-feature -Xclang +ptx64 \
    -nocudalib -nocudainc -O3 -S native/dsp/hdz/cuda_kernels.cu -o native/dsp/hdz/cuda_kernels.ptx
  mv "$ROOT/native/dsp/hdz/cuda_kernels.ptx" "$TMP_PTX"
fi

python3 - "$TMP_PTX" "$OUT_H" <<'PY'
import sys
raw = open(sys.argv[1], "r", encoding="utf-8").read().splitlines()
lines = [l for l in raw if l.strip() and not l.lstrip().startswith("//")]
ptx = ("\n".join(lines) + "\n").encode("utf-8")
out = open(sys.argv[2], "w", encoding="utf-8", newline="\n")
out.write("// Auto-generated from native/dsp/hdz/cuda_kernels.cu via scripts/build-cuda-ptx.sh.\n")
out.write("// Do not edit by hand; edit cuda_kernels.cu and re-run scripts/build-cuda-ptx.sh.\n")
out.write("#pragma once\n\nnamespace hdz::cuda {\n\n")
out.write("inline constexpr const char kHdzCudaPtx[] = {\n")
for i in range(0, len(ptx), 24):
    chunk = ptx[i:i+24]
    out.write("  " + ",".join(str(b if b < 128 else b - 256) for b in chunk) + ",\n")
out.write("  0\n};\n\n}  // namespace hdz::cuda\n")
print(f"Generated {sys.argv[2]} ({len(ptx)} bytes of PTX)")
PY
