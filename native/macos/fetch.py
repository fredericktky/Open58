# SPDX-License-Identifier: GPL-2.0-only
"""Fetch the pinned GPL receiver sources or verify an offline source tree."""
from pathlib import Path
import hashlib
import subprocess
import sys
import tempfile
import urllib.request

REV = "93c3791ab9f0cba1915e27996086ee7f4922ef8e"
BASE = f"https://raw.githubusercontent.com/jiwanlee0502-create/fpvforlaptap/{REV}/third_party/wifi-sdr/"
FILES = {
    "src/ax8852a.cpp": "dbb67a3f6cce12e255b84787b1c5a6c4d826ee6d68328c0586cbe5cd1984c86d",
    "src/ax8852a.h": "483df12170b0bc52a3cf57f0ef74fb3c36f622370c2239ce4dc55e24cea1c703",
    "src/ax8852a_tables.h": "901dfb9efe4f0fd7e98da58d54d70c7053ee3afaa1abfc21926e7babf0143fb9",
    "src/bulkin88xx.h": "73a5aa0fbd3ad7a732340c1c56b57bfa91f56f1118c9bf88ec8966e011d2cf98",
    "tools/ax8852a/strm.S": "ce7b2749987d1c6eb5843f590659bdd4839ba066c0a0f2e87c350189b605283b",
    "tools/ax8852a/README.md": "4c448e80ca860e45d7eaf2af083392872a8cde030864d7ce62ea06cd711939a1",
    "tools/ax8852a/u3.py": "d441f944fbf56c1740fe33fb2d7281a06acb564e85907203649be04c8f7b169a",
}

def main():
    if len(sys.argv) > 2:
        raise SystemExit("usage: python3 fetch.py [offline-source-directory]")
    here = Path(__file__).resolve().parent
    target = here / "build" / "vendor"
    target.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        stage = Path(tmp)
        for path, digest in FILES.items():
            name = Path(path).name
            if len(sys.argv) == 2:
                data = (Path(sys.argv[1]) / name).read_bytes()
            else:
                with urllib.request.urlopen(BASE + path, timeout=30) as f:
                    data = f.read(524288)
            if hashlib.sha256(data).hexdigest() != digest:
                raise SystemExit("SHA-256 mismatch: " + name)
            (stage / name).write_bytes(data)
        subprocess.run(["patch", "-p1", "-i", str(here / "ax8852a.patch")], cwd=stage, check=True)
        target.mkdir(exist_ok=True)
        for path in FILES:
            name = Path(path).name
            (stage / name).replace(target / name)
        (target / ".verified").write_text(REV + "\n")

if __name__ == "__main__":
    main()
