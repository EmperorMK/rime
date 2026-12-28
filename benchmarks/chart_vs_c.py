#!/usr/bin/env python3
"""Render the Rime vs C benchmark chart from results_rime_vs_c_*.json."""

import json
import os
import statistics
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        ROOT, "benchmarks", "results_rime_vs_c_2026-12-28.json"
    )
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        ROOT, "benchmarks", "chart_rime_vs_c_2026-12-28.png"
    )
    data = json.load(open(src))
    workloads = list(data["workloads"].keys())

    rime, native, c, rbuild, nbuild, cbuild = [], [], [], [], [], []
    for w in workloads:
        e = data["workloads"][w]
        rime.append(statistics.median(e["rime_runtime_ms"]))
        native.append(statistics.median(e["native_runtime_ms"]))
        c.append(statistics.median(e["c_runtime_ms"]))
        rbuild.append(statistics.median(e["rime_build_cold_ms"]))
        nbuild.append(statistics.median(e["native_build_cold_ms"]))
        cbuild.append(statistics.median(e["c_build_ms"]))

    fig, axes = plt.subplots(1, 3, figsize=(19, 6.5))
    x = range(len(workloads))
    width = 0.26
    colors = ["#015dfe", "#f59e0b", "#10b981"]

    def grouped(ax, series, labels, title, ylabel, log=False):
        for i, (vals, label) in enumerate(zip(series, labels)):
            ax.bar(
                [p + (i - 1) * width for p in x], vals, width, label=label,
                color=colors[i], edgecolor="white", linewidth=0.6,
            )
        ax.set_xticks(list(x))
        ax.set_xticklabels(workloads, rotation=0)
        ax.set_title(title, fontsize=13, fontweight="bold")
        ax.set_ylabel(ylabel)
        if log:
            ax.set_yscale("log")
        ax.grid(axis="y", alpha=0.3, which="both")
        ax.legend(fontsize=10)

    grouped(
        axes[0], [rime, native, c],
        ["Rime (C99 backend, gcc -O3)", "Rime (native x86-64)", "C (gcc -O3)"],
        "Runtime (median of 21 runs, log scale)", "ms (lower is better)", log=True,
    )
    for bars in axes[0].patches:
        pass
    grouped(
        axes[1], [rbuild, nbuild, cbuild],
        ["Rime C99 cold build", "Rime native cold build", "C gcc -O3"],
        "Cold build time (median of 7 runs)", "ms (lower is better)",
    )

    ax = axes[2]
    ratios_c99 = [r / c for r, c in zip(rime, c)]
    ratios_nat = [n / c for n, c in zip(native, c)]
    ax.bar([p - width / 2 for p in x], ratios_c99, width, label="Rime C99 / C", color=colors[0])
    ax.bar([p + width / 2 for p in x], ratios_nat, width, label="Rime native / C", color=colors[1])
    ax.axhline(1.0, color="black", linestyle="--", linewidth=1, label="parity (1.0x)")
    ax.set_xticks(list(x))
    ax.set_xticklabels(workloads)
    ax.set_title("Runtime ratio vs C (smaller = faster than C)", fontsize=13, fontweight="bold")
    ax.set_ylabel("x")
    ax.grid(axis="y", alpha=0.3)
    ax.legend(fontsize=10)

    env = data["env"]
    fig.suptitle(
        "Rime 0.8.0-alpha vs C — AMD EPYC 9655P, 2-CPU cgroup, gcc 14.2.0, "
        f"Debian 13, {env['date']}",
        fontsize=13,
    )
    fig.text(
        0.01, 0.01,
        "Container (gVisor/Podman), 2 vCPU limit, 953 MiB memory limit. "
        "Indicative only, not bare-metal. Outputs verified identical across all three binaries.",
        fontsize=9, color="#555555",
    )
    fig.tight_layout(rect=[0, 0.03, 1, 0.95])
    fig.savefig(out, dpi=160)
    fig.savefig(out[:-4] + ".svg")
    print("wrote", out)


if __name__ == "__main__":
    main()
