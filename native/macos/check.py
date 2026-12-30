# SPDX-License-Identifier: GPL-2.0-only
"""No USB access. The mock executable cannot claim or modify an adapter."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

def run(args, code=0, **kwargs):
    p = subprocess.run(args, stderr=subprocess.PIPE, timeout=90, **kwargs)
    log = p.stderr.decode()
    if p.returncode != code:
        raise SystemExit(f"{args} returned {p.returncode}\n{log[-900:]}")
    return log

def require(log, pattern):
    if not re.search(pattern, log):
        raise SystemExit(f"missing {pattern!r} in\n{log[-900:]}")

base = ["build/mock", "--headless", "--tx20", "5658"]
env = dict(os.environ, TX20_TEST="zero")
env.pop("TX20_TEST_GAP", None)
for value in ["5599", "5951", "5658x", "nan", "0"]:
    run(base[:-1]+[value], 2, env=env)
run(base+["--offset", "1234"], 2, env=env)
run(base+["--cs16"], 2, env=env)
run(base, 2, env=dict(env, TX20_TEST="fail"))
log = run(base+["--seconds", "2"], 1, env=dict(env, TX20_TEST_GAP="1"))
require(log, r"hw_gaps=1 resets=[1-9]")
require(log, r"frames=0 .*invalid=0")
log = run(base+["--seconds", "1"], 1, env=dict(env, TX20_TEST="flood"))
require(log, r"queue_drops=[1-9]")
with tempfile.TemporaryDirectory(dir="build") as temp:
    signal = str(Path(temp) / "modes.cs16")
    run(["build/hdz_tests", "--write", signal, "modes"])
    with open(signal, "rb") as f, subprocess.Popen(["build/pack"], stdin=f, stdout=subprocess.PIPE) as pack:
        log = run(["build/mock", "--headless", "--offset", "-2000000"], stdin=pack.stdout)
        if pack.wait(timeout=10):
            raise SystemExit("packing failed")
    require(log, r"pairs=120012800 frames=1[0-9][0-9] locked=1 .*mode=1080p30 .*invalid=0")
    print(log.strip())
print("Passed CLI validation, missing adapter, discontinuity, overload and packed-IQ replay.")

