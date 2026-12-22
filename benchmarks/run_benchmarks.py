#!/usr/bin/env python3
"""Benchmark driver for the Rime compiler using the integration test corpus.

For every program in tests/integration this measures:
  * Rime frontend phase times (rime check --stats),
  * end-to-end rime build (frontend + C bootstrap compiler),
  * the C bootstrap step alone (gcc on the emitted C),
  * peak RSS of the rime process,
and prints Markdown tables.

Numbers are indicative only: this host is a virtualized container (see
BENCHMARKS.md). Usage: python3 benchmarks/run_benchmarks.py [--runs N]
"""

import argparse
import glob
import os
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIME = os.path.join(ROOT, "build", "rime")
CORPUS = sorted(glob.glob(os.path.join(ROOT, "tests", "integration", "*.rime")))


def sh(cmd, cwd=None):
    return subprocess.run(cmd, cwd=cwd or ROOT, capture_output=True, text=True)


def measure(cmd, cwd=None):
    """Run cmd; return (ok, wall_seconds, peak_rss_kb)."""
    start = time.perf_counter()
    pid = os.fork()
    if pid == 0:
        devnull = os.open(os.devnull, os.O_WRONLY)
        os.dup2(devnull, 1)
        os.dup2(devnull, 2)
        try:
            os.chdir(cwd or ROOT)
            os.execvp(cmd[0], cmd)
        finally:
            os._exit(127)
    _, status, ru = os.wait4(pid, 0)
    wall = time.perf_counter() - start
    ok = os.WIFEXITED(status) and os.WEXITSTATUS(status) == 0
    return ok, wall, ru.ru_maxrss


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=3)
    args = ap.parse_args()

    results = []
    tmp = tempfile.mkdtemp(prefix="rime_bench_")
    for src in CORPUS:
        name = os.path.basename(src)[:-5]
        lines = sum(1 for _ in open(src, errors="replace"))
        stats = ""
        r = sh([RIME, "check", src, "--stats"])
        for line in r.stderr.splitlines():
            if line.startswith("stats:"):
                stats = line[len("stats: "):]
                break
        build_ms, build_rss = [], []
        for _ in range(args.runs):
            out = os.path.join(tmp, name)
            ok, wall, rss = measure([RIME, "build", src, "--release", "-o", out])
            if not ok:
                build_ms = []
                break
            build_ms.append(wall * 1000.0)
            build_rss.append(rss)
        gcc_ms = []
        emit = sh([RIME, "--emit-c", src, "--release"])
        if emit.returncode == 0:
            c_path = os.path.join(tmp, name + ".c")
            with open(c_path, "w") as f:
                f.write(emit.stdout)
            for _ in range(args.runs):
                ok, wall, _ = measure(["gcc", "-std=c99", "-O3", "-o",
                                      os.path.join(tmp, name + "_c"), c_path])
                if not ok:
                    gcc_ms = []
                    break
                gcc_ms.append(wall * 1000.0)
        results.append((name, lines, stats,
                        statistics.median(build_ms) if build_ms else None,
                        max(build_rss) if build_rss else None,
                        statistics.median(gcc_ms) if gcc_ms else None))

    print(f"\n## Rime integration-corpus benchmark ({len(results)} programs, "
          f"median of {args.runs} runs)\n")
    print("| program | lines | frontend phases (check --stats) | rime build (ms) | build peak RSS (MB) | gcc on emitted C (ms) |")
    print("| :--- | ---: | :--- | ---: | ---: | ---: |")
    for name, lines, stats, build, rss, gcc in results:
        b = f"{build:.1f}" if build else "-"
        m = f"{rss / 1024.0:.1f}" if rss else "-"
        g = f"{gcc:.1f}" if gcc else "-"
        print(f"| {name} | {lines} | {stats or '-'} | {b} | {m} | {g} |")
    builds = [r[3] for r in results if r[3]]
    gccs = [r[5] for r in results if r[5]]
    if builds and gccs:
        print(f"\n- Median rime build: {statistics.median(builds):.1f} ms")
        print(f"- Median gcc step: {statistics.median(gccs):.1f} ms")
        print(f"- Median Rime-only share: {statistics.median(builds) - statistics.median(gccs):.1f} ms")
    return 0


if __name__ == "__main__":
    sys.exit(main())
