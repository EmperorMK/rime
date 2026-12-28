#!/usr/bin/env python3
"""Benchmark Rime against C on the five standard workloads.

Both sides are compiled with gcc -O3:
  * Rime: `rime build <w>.rime --release -o <bin>` (the C99 backend invokes
    `gcc -std=c99 -w -O3`; the emitted C is saved for inspection).
  * C:    `gcc -O3 <w>.c -o <bin>`.

Outputs of both binaries are verified identical before timing.
Usage: python3 benchmarks/bench_vs_c.py [--runs 9] [--build-runs 5]
"""

import argparse
import json
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RIME = os.path.join(ROOT, "build", "rime")
PROGS = os.path.join(ROOT, "benchmarks", "programs")
WORKLOADS = ["fib", "primes", "collatz", "mandelbrot", "match_eval"]


def run(cmd, env=None, cwd=ROOT):
    return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True)


def time_runs(cmd, runs):
    times = []
    out = None
    for _ in range(runs):
        t0 = time.perf_counter()
        r = subprocess.run(cmd, capture_output=True, text=True)
        dt = time.perf_counter() - t0
        if r.returncode != 0:
            raise RuntimeError(f"{cmd} failed rc={r.returncode}: {r.stderr}")
        if out is None:
            out = r.stdout
        elif r.stdout != out:
            raise RuntimeError(f"{cmd} output changed between runs")
        times.append(dt * 1000.0)
    return out, times


def time_interleaved(bins, runs):
    """Time several binaries in round-robin order so drift hits all equally."""
    times = {name: [] for name in bins}
    outs = {name: None for name in bins}
    order = list(bins.items())
    for _ in range(runs):
        for name, cmd in order:
            t0 = time.perf_counter()
            r = subprocess.run(cmd, capture_output=True, text=True)
            dt = time.perf_counter() - t0
            if r.returncode != 0:
                raise RuntimeError(f"{cmd} failed rc={r.returncode}: {r.stderr}")
            if outs[name] is None:
                outs[name] = r.stdout
            elif r.stdout != outs[name]:
                raise RuntimeError(f"{cmd} output changed between runs")
            times[name].append(dt * 1000.0)
    return outs, times


def build_time(cmd, runs, env, fresh_cache=False):
    times = []
    for _ in range(runs):
        run_env = env
        if fresh_cache:
            run_env = dict(env, RIME_CACHE_DIR=tempfile.mkdtemp(prefix="rime_cache_"))
        t0 = time.perf_counter()
        r = run(cmd, env=run_env)
        dt = time.perf_counter() - t0
        if r.returncode != 0:
            raise RuntimeError(f"build failed: {' '.join(cmd)}\n{r.stderr}")
        times.append(dt * 1000.0)
    return times


def env_info():
    def sh(c):
        r = run(c)
        out = (r.stdout or "") + (r.stderr or "")
        return out.strip().splitlines()[0] if out.strip() else "unknown"

    info = {
        "date": time.strftime("%Y-%m-%d %H:%M:%S UTC", time.gmtime()),
        "os": sh(["bash", "-c", "source /etc/os-release && echo $PRETTY_NAME"]),
        "kernel": platform.release(),
        "arch": platform.machine(),
        "cpu": sh(["bash", "-c", "grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | xargs"]),
        "ncpu": os.cpu_count(),
        "gcc": sh(["gcc", "--version"]),
        "rime": sh([RIME, "--version"]),
        "python": platform.python_version(),
    }
    try:
        info["cpu_limit"] = open("/sys/fs/cgroup/cpu.max").read().strip()
    except OSError:
        info["cpu_limit"] = "unknown"
    try:
        info["mem_limit"] = open("/sys/fs/cgroup/memory.max").read().strip()
    except OSError:
        info["mem_limit"] = "unknown"
    return info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=9)
    ap.add_argument("--build-runs", type=int, default=5)
    ap.add_argument("--json", default=None)
    args = ap.parse_args()

    if not os.path.exists(RIME):
        sys.exit(f"missing compiler: {RIME}")
    if run(["gcc", "--version"]).returncode != 0:
        sys.exit("gcc not found; run setup_toolchain.sh first")

    tmp = tempfile.mkdtemp(prefix="rime_vs_c_")
    cache = os.path.join(tmp, "rime_cache")
    os.makedirs(cache, exist_ok=True)
    build_env = dict(os.environ, RIME_CACHE_DIR=cache)

    results = {"env": env_info(), "workloads": {}}

    for w in WORKLOADS:
        rime_src = os.path.join(PROGS, w + ".rime")
        c_src = os.path.join(PROGS, w + ".c")
        rime_bin = os.path.join(tmp, w + ".rime.bin")
        native_bin = os.path.join(tmp, w + ".rime-native.bin")
        c_bin = os.path.join(tmp, w + ".c.bin")
        emitted_c = os.path.join(tmp, w + ".emitted.c")

        r = run([RIME, "--emit-c", rime_src, "--release"])
        if r.returncode != 0 or not r.stdout:
            raise RuntimeError(f"emit-c failed for {w}: {r.stderr}")
        with open(emitted_c, "w") as f:
            f.write(r.stdout)

        rime_build_cold = build_time(
            [RIME, "build", rime_src, "--release", "-o", rime_bin], args.build_runs, build_env,
            fresh_cache=True,
        )
        rime_build_warm = build_time(
            [RIME, "build", rime_src, "--release", "-o", rime_bin], args.build_runs, build_env,
            fresh_cache=False,
        )
        native_build_cold = build_time(
            [RIME, "build", rime_src, "--release", "--native", "-o", native_bin],
            args.build_runs, build_env, fresh_cache=True,
        )
        native_build_warm = build_time(
            [RIME, "build", rime_src, "--release", "--native", "-o", native_bin],
            args.build_runs, build_env, fresh_cache=False,
        )
        c_build = build_time(["gcc", "-O3", c_src, "-o", c_bin], args.build_runs, build_env)

        outs, times = time_interleaved(
            {"rime": [rime_bin], "native": [native_bin], "c": [c_bin]}, args.runs
        )
        rime_out, native_out, c_out = outs["rime"], outs["native"], outs["c"]
        rime_times, native_times, c_times = times["rime"], times["native"], times["c"]
        match = rime_out == c_out and native_out == c_out

        results["workloads"][w] = {
            "output": rime_out.strip(),
            "output_match": match,
            "rime_runtime_ms": rime_times,
            "native_runtime_ms": native_times,
            "c_runtime_ms": c_times,
            "rime_build_cold_ms": rime_build_cold,
            "rime_build_warm_ms": rime_build_warm,
            "native_build_cold_ms": native_build_cold,
            "native_build_warm_ms": native_build_warm,
            "c_build_ms": c_build,
            "emitted_c": emitted_c,
            "rime_bin": rime_bin,
            "native_bin": native_bin,
            "c_bin": c_bin,
        }
        entry = results["workloads"][w]
        print(
            f"{w:12s} rime c99 med={statistics.median(rime_times):8.2f} ms  "
            f"rime native med={statistics.median(native_times):8.2f} ms  "
            f"c med={statistics.median(c_times):8.2f} ms  "
            f"native/c={statistics.median(native_times)/statistics.median(c_times):6.2f}x  "
            f"match={match}  out={rime_out.strip()[:40]}",
            flush=True,
        )

    env = results["env"]
    print("\n## Environment\n")
    for k, v in env.items():
        print(f"- {k}: {v}")
    print("\n## Runtime (ms, gcc -O3 for Rime C99 backend and C; native x86-64 backend)")
    print()
    print("| workload | Rime C99 median | Rime native median | C median | Rime C99/C | Rime native/C | output match |")
    print("| :--- | ---: | ---: | ---: | ---: | ---: | :--- |")
    for w in WORKLOADS:
        e = results["workloads"][w]
        rm = statistics.median(e["rime_runtime_ms"])
        nm = statistics.median(e["native_runtime_ms"])
        cm = statistics.median(e["c_runtime_ms"])
        print(
            f"| {w} | {rm:.2f} | {nm:.2f} | {cm:.2f} | {rm/cm:.2f}x | {nm/cm:.2f}x | {e['output_match']} |"
        )
    print("\n## Runtime min (ms)\n")
    print("| workload | Rime C99 min | Rime native min | C min |")
    print("| :--- | ---: | ---: | ---: |")
    for w in WORKLOADS:
        e = results["workloads"][w]
        print(
            f"| {w} | {min(e['rime_runtime_ms']):.2f} | {min(e['native_runtime_ms']):.2f} | "
            f"{min(e['c_runtime_ms']):.2f} |"
        )
    print("\n## Build time (ms, median of %d)\n" % args.build_runs)
    print("| workload | Rime C99 cold | Rime C99 warm/cached | Rime native cold | Rime native warm/cached | C (gcc -O3) |")
    print("| :--- | ---: | ---: | ---: | ---: | ---: |")
    for w in WORKLOADS:
        e = results["workloads"][w]
        rb = statistics.median(e["rime_build_cold_ms"])
        rw = statistics.median(e["rime_build_warm_ms"])
        nb = statistics.median(e["native_build_cold_ms"])
        nw = statistics.median(e["native_build_warm_ms"])
        cb = statistics.median(e["c_build_ms"])
        print(f"| {w} | {rb:.1f} | {rw:.1f} | {nb:.1f} | {nw:.1f} | {cb:.1f} |")

    if args.json:
        with open(args.json, "w") as f:
            json.dump(results, f, indent=2)
        print(f"\nsaved {args.json}")


if __name__ == "__main__":
    main()
