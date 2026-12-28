#!/usr/bin/env python3
"""Compare two native-backend compiler binaries on the standard workloads.

Usage: python3 benchmarks/compare_native.py OLD_RIME NEW_RIME [--runs 31]

Builds a native binary per workload with each compiler, verifies both
outputs match, then times them in round-robin order so drift hits both
equally. Prints median/min/mean per workload.
"""

import argparse
import os
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROGS = os.path.join(ROOT, "benchmarks", "programs")
WORKLOADS = ["fib", "primes", "collatz", "mandelbrot", "match_eval"]


def build(rime, src, out):
    r = subprocess.run(
        [rime, "build", src, "--release", "--native", "-o", out],
        cwd=ROOT, capture_output=True, text=True,
    )
    if r.returncode != 0:
        sys.exit(f"build failed: {' '.join([rime, src])}\n{r.stdout}{r.stderr}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("old")
    ap.add_argument("new")
    ap.add_argument("--runs", type=int, default=31)
    ap.add_argument("--workloads", nargs="*", default=WORKLOADS)
    args = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix="rime_cmp_")
    print(f"runs={args.runs} tmp={tmp}")
    for w in args.workloads:
        src = os.path.join(PROGS, w + ".rime")
        old_bin = os.path.join(tmp, w + ".old")
        new_bin = os.path.join(tmp, w + ".new")
        build(args.old, src, old_bin)
        build(args.new, src, new_bin)
        times = {"old": [], "new": []}
        outs = {}
        for _ in range(args.runs):
            for name, binary in (("old", old_bin), ("new", new_bin)):
                t0 = time.perf_counter()
                r = subprocess.run([binary], capture_output=True, text=True)
                dt = (time.perf_counter() - t0) * 1000.0
                if r.returncode != 0:
                    sys.exit(f"{binary} failed rc={r.returncode}")
                if name in outs and outs[name] != r.stdout:
                    sys.exit(f"{binary} output changed between runs")
                outs[name] = r.stdout
                times[name].append(dt)
        match = outs["old"] == outs["new"]
        om = statistics.median(times["old"])
        nm = statistics.median(times["new"])
        print(
            f"{w:12s} old med={om:8.2f} ms  new med={nm:8.2f} ms  "
            f"delta={nm - om:+7.2f} ms ({100.0 * (nm - om) / om:+5.1f}%)  "
            f"old min={min(times['old']):8.2f}  new min={min(times['new']):8.2f}  "
            f"match={match} out={outs['new'].strip()[:24]}",
            flush=True,
        )


if __name__ == "__main__":
    main()
