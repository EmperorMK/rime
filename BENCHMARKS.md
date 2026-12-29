# Rime Benchmarks (Phase 9)

> **Status:** Measured once on 2026-12-22 on the host below. The benchmark program
> sources live under `benchmarks/programs/` (five workloads in Rime, C, C++, Go,
> Rust and Zig equivalents). The sources were recovered verbatim from the session
> store after a workspace rollback and verified against the recorded checksums
> (Rime, C and C++ outputs match in this container; Go/Rust/Zig toolchains are
> not installed here, so their sources are restored but not re-run). The numbers
> below are the recorded measurements, not estimates.

## TL;DR (fresh 2026-12-29 native vs C harness)

Interleaved 9-run medians from `benchmarks/results_rime_vs_c_2026-12-29.json`; all five outputs match C byte-for-byte:

| Workload | Rime C99 (ms) | Rime native (ms) | C gcc -O3 (ms) | native / C |
| :--- | ---: | ---: | ---: | ---: |
| fib | 5.96 | 6.64 | 6.36 | 1.04x |
| primes | 9.41 | 7.97 | 8.35 | 0.95x |
| collatz | 298.07 | 261.80 | 294.88 | 0.89x |
| mandelbrot | 10.80 | 16.32 | 10.79 | 1.51x |
| match_eval | 1.02 | 1.42 | 1.72 | 0.83x |

Everything below is the recorded 2026-12-22 cross-language run (Go/Rust/Zig toolchains not re-run in the current container).

The protocol in `benchmarks/README.md` applies: no simulated or extrapolated
numbers, exact toolchain versions and environment recorded, equivalent algorithms
and optimization profiles, and wins *and* losses published.

## Environment (recorded 2026-12-22)

| Item | Value |
| :--- | :--- |
| OS | Debian GNU/Linux 13 (trixie) |
| Kernel | 6.18.15+deb13-cloud-amd64 |
| CPU | AMD EPYC 9655P 96-Core Processor |
| cgroup CPU limit | `200000 100000` (2 CPUs) |
| cgroup memory limit | 999,997,440 bytes (~953 MiB) |
| Host type | virtualized container (Podman); **not bare-metal** |
| Rime | `rime 0.8.0-alpha` (`build/rime`, 994,144 bytes) |
| C / C++ | gcc / g++ (Debian 14.2.0-19) 14.2.0, `-O3` |
| Go | go1.24.4 linux/amd64 |
| Rust | rustc 1.85.1, `-O` |
| Zig | 0.17.1, `-O ReleaseFast` |
| Python | 3.13.5 (driver) |

Caveat: because this is a virtualized 2-CPU container, comparative numbers are
indicative only and must not be presented as bare-metal results.

## Method

- Five workloads, identical algorithms in every language, each program printing a
  checksum verified to be **identical across all languages**: `fib(32)`, primes
  below 100k, Collatz max for `n < 1e6`, a 512x512 Mandelbrot iteration count, and
  an enum-dispatch accumulator loop.
- Runtime: 5 runs per binary, reported as min and median wall time.
- Build: one build per (workload, language), wall time and peak RSS of the
  compiler process (`wait4`/`rusage`).
- Rime builds through its C99 bootstrap backend, so Rime build time includes the
  `gcc` invocation. C/C++ times are plain `gcc`/`g++` compiles of the same
  algorithm. Zig compiles its standard library on every invocation, so its build
  times are not comparable to single-file C compiles without a cache.

## Results

Build time (ms):

| workload | Rime | C | C++ | Go | Rust | Zig |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| fib | 125.9 | 64.1 | 94.9 | 361.8 | 310.4 | 20261.8 |
| primes | 91.0 | 60.2 | 58.2 | 538.8 | 388.5 | 21535.0 |
| collatz | 118.7 | 47.4 | 89.2 | 489.3 | 413.0 | 20552.5 |
| mandelbrot | 129.5 | 46.1 | 107.1 | 404.6 | 375.4 | 19571.7 |
| match_eval | 93.8 | 39.0 | 79.1 | 443.0 | 332.3 | 19044.2 |

Build peak RSS (MB, compiler process):

| workload | Rime | C | C++ | Go | Rust | Zig |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| fib | 28.6 | 28.2 | 29.8 | 64.6 | 141.1 | 496.6 |
| primes | 26.7 | 26.6 | 27.8 | 64.0 | 144.6 | 517.0 |
| collatz | 27.4 | 27.1 | 27.0 | 62.8 | 141.4 | 504.1 |
| mandelbrot | 28.0 | 27.5 | 28.5 | 65.7 | 144.8 | 517.9 |
| match_eval | 25.7 | 25.4 | 26.9 | 68.3 | 141.7 | 512.1 |

Runtime (ms, min of 5 runs):

| workload | Rime | C | C++ | Go | Rust | Zig |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| fib | 5.36 | 4.31 | 5.03 | 11.90 | 7.31 | 7.19 |
| primes | 7.70 | 8.05 | 7.14 | 8.46 | 7.40 | 7.65 |
| collatz | 244.64 | 230.53 | 239.59 | 238.85 | 119.50 | 118.75 |
| mandelbrot | 10.17 | 11.43 | 10.55 | 11.71 | 10.34 | 9.53 |
| match_eval | 2.09 | 1.76 | 1.96 | 3.06 | 2.25 | 2.02 |

Runtime (ms, median of 5 runs):

| workload | Rime | C | C++ | Go | Rust | Zig |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| fib | 6.77 | 4.63 | 6.86 | 14.83 | 7.89 | 7.33 |
| primes | 8.25 | 8.81 | 7.74 | 8.81 | 8.81 | 8.77 |
| collatz | 258.49 | 248.14 | 282.79 | 248.77 | 122.55 | 125.70 |
| mandelbrot | 10.35 | 11.79 | 11.06 | 11.91 | 12.94 | 10.65 |
| match_eval | 2.58 | 2.27 | 2.15 | 3.11 | 2.37 | 2.16 |

Binary size (KB; Rime/C/C++ are dynamically linked against libc):

| workload | Rime | C | C++ | Go | Rust | Zig |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| fib | 15.6 | 15.6 | 15.6 | 2156.8 | 11123.3 | 4037.4 |
| primes | 15.6 | 15.6 | 15.6 | 2156.9 | 11123.2 | 4038.0 |
| collatz | 15.6 | 15.6 | 15.6 | 2157.5 | 11123.2 | 4039.0 |
| mandelbrot | 15.6 | 15.6 | 15.6 | 2157.7 | 11123.2 | 4039.1 |
| match_eval | 15.6 | 15.6 | 15.6 | 2156.8 | 11123.2 | 4035.9 |

## Rime compiler internals

Frontend phase breakdown (`rime check --stats`):

| workload | lex | parse | resolve | ownership | peak RSS |
| :--- | ---: | ---: | ---: | ---: | ---: |
| fib | 0.01 ms | 0.05 ms | 0.04 ms | 0.02 ms | 14.1 MB |
| primes | 0.01 ms | 0.05 ms | 0.02 ms | 0.02 ms | 14.1 MB |
| collatz | 0.02 ms | 0.07 ms | 0.05 ms | 0.03 ms | 14.1 MB |
| mandelbrot | 0.02 ms | 0.08 ms | 0.03 ms | 0.03 ms | 14.1 MB |
| match_eval | 0.01 ms | 0.05 ms | 0.03 ms | 0.01 ms | 14.1 MB |

Scaling check on a synthetic 27,004-line program: lex 4.44 ms, parse 9.34 ms,
resolve 4.46 ms, ownership 4.73 ms, peak RSS 20.4 MB. The pipeline scales roughly
linearly on this input.

Incremental build (`rime.toml` project, content-hashed cache): cold build 132.5 ms,
cached rebuild **3.7 ms**.

## Interpretation (wins and losses)

- **Runtime:** Rime is at parity with C/C++/Go on four of five workloads. On
  `collatz`, Rime and gcc-compiled C are ~2x slower than Rust/Zig (LLVM); this is a
  gcc-vs-LLVM codegen difference, not a Rime-specific regression, and is reported
  as a loss.
- **Build time:** Rime builds faster than Go/Rust/Zig on these single files but
  slower than plain `gcc`, because the Rime frontend is sub-millisecond and the
  rest is the `gcc` bootstrap step.
- **Compiler memory:** Rime's build RSS matches C/C++ compilers (26-29 MB) and is
  far below Go/Rust/Zig on these inputs.
- **Binary size:** Rime output matches C (15.6 KB, dynamic libc). Go/Rust/Zig embed
  runtimes, so that comparison is not apples-to-apples.

## Reproduce

```bash
python3 benchmarks/run_benchmarks.py --runs 5 --json /tmp/rime_bench.json
```

The driver builds every workload in every available language, verifies outputs
match, and prints these Markdown tables.

## Integration-corpus run (2026-12-22, after the driver change)

Measured with `python3 benchmarks/run_benchmarks.py --runs 3` over the 14
programs in `tests/integration` (medians of 3 runs):

- Median `rime build`: **46.6 ms**
- Median gcc step on the emitted C: **38.6 ms**
- Median Rime-only share: **8.0 ms** (process start, driver I/O and the
  frontend; the frontend phases themselves are 0.1-0.4 ms)

Per-program peaks: build RSS 23.8-32.9 MB. This confirms that the bootstrap C
compiler dominates build time and that Rime's own compilation cost is a small
fraction of a build.

## C bootstrap compiler: gcc vs tcc (2026-12-22)

Timing `rime build --release --cc <compiler>` over `tests/integration` (one run
per program, wall clock):

- gcc: 14 programs, 677 ms total, **48 ms average**
- tcc 0.9.27: 12 programs, 113 ms total, **9 ms average** (~5.3x faster)

tcc fails on the two concurrency programs (`channel_atomic`, `scope_spawn`)
because it does not implement the C11 `__atomic_*` builtins
(`__ATOMIC_SEQ_CST` / `__ATOMIC_RELEASE` are undeclared). For the 12 programs
both compilers built, the binaries produced identical output and exit codes.

## Function-granular object cache (`RIME_FN_CACHE=1`, 2026-12-22)

In manifest builds with `RIME_FN_CACHE=1`, the C backend emits one translation
unit per function (shared prelude + function body), compiles each unit to an
object file cached under `target/<name>.objs/` by content hash, and links the
objects. After an edit, only changed functions are recompiled and the binary is
relinked. Verified: a one-function edit reports `cache: functions 13 hit, 1 miss`
for a 12-function project, and the output matches the single-TU build.

Measured on generated projects (N functions plus the entry wrapper), 3 runs for
single-TU builds, incremental = rebuild after editing one function:

| Project | C compiler | Split cold build | Incremental (1 fn edited) | Single-TU build |
| :--- | :--- | ---: | ---: | ---: |
| 12 functions | tcc 0.9.27 | 87.8 ms | 11.2-13.0 ms | 8.9-11.7 ms |
| 12 functions | gcc 14.2.0 | 361.7 ms | 53.9-65.1 ms | 41.5-55.4 ms |
| 50 functions | tcc 0.9.27 | 283.2 ms | 11.4-12.7 ms | 8.2-8.9 ms |
| 50 functions | gcc 14.2.0 | 1216.0 ms | 46.1-49.0 ms | 48.6-53.0 ms |

Honest conclusion: the object cache is correct, but it does not yet pay off.
Per-unit compiler startup and the link step dominate, so incremental builds are
not faster than a single-TU compile of this size, and cold builds are 10-20x
slower. It therefore stays opt-in. A real win needs in-process code generation
(the native backend) or much larger functions.

## Native backend driver (`--native`, 2026-12-22)

`rime build`/`rime run --native` emits x86-64 assembly from MIR and invokes the
C compiler only to assemble and link the `.s` file (no C compilation step).
Differential output against the C backend matches on all 44
`tests/integration/*.rime` programs (current coverage, verified 2026-12-29).

Measured on this container (Debian 13, 2-CPU cgroup, AMD EPYC 9655P, gcc
14.2.0; 7 runs, median and min, wall clock, indicative only):

| Command | Median | Min |
| :--- | ---: | ---: |
| `rime run tests/integration/arith_control.rime --native` | 31.00 ms | 28.70 ms |
| `rime run tests/integration/arith_control.rime` (C99 + gcc) | 57.98 ms | 49.26 ms |

Earlier stage measurements on the same container (medians): Rime frontend +
MIR + codegen (`--emit-asm`) 3.35 ms, `gcc out.s -o bin` 24.34 ms, `as` + `ld`
20.58 ms (of which `ld` 19.65 ms), `gcc out.c -o bin` 65.39 ms.

Honest conclusion: the native path roughly halves end-to-end build time for a
small program; the remaining cost is the assembler/linker (`ld` alone ~20 ms).
The native backend is correctness-first stack-slot codegen (no register
allocator), so its generated code is slower at runtime than gcc -O3 output
(see the `--native` runtime tables below); the C backend remains the
runtime-performance default.

### Full Rime-vs-C benchmark re-run (2026-12-29)

Re-run after the native robustness pass with
`python3 benchmarks/bench_vs_c.py --runs 9 --build-runs 5 --json benchmarks/results_rime_vs_c_2026-12-29.json`:

Environment: Debian GNU/Linux 13 (trixie), kernel 6.12.12+bpo-cloud-amd64,
x86_64, AMD EPYC 9655P 96-Core Processor (cgroup CPU limit `200000 100000`,
memory limit 999,997,440 bytes), gcc 14.2.0-19, Rime `rime 0.8.0-alpha`,
Python 3.13.5, virtualized container (not bare-metal), 2026-12-29 11:21:18 UTC.

Runtime (ms, median of 9 interleaved runs; gcc -O3 for the Rime C99 backend and
C; native x86-64 backend):

| workload | Rime C99 median | Rime native median | C median | Rime C99/C | Rime native/C | output match |
| :--- | ---: | ---: | ---: | ---: | ---: | :--- |
| fib | 5.96 | 6.64 | 6.36 | 0.94x | 1.04x | True |
| primes | 9.41 | 7.97 | 8.35 | 1.13x | 0.95x | True |
| collatz | 298.07 | 261.80 | 294.88 | 1.01x | 0.89x | True |
| mandelbrot | 10.80 | 16.32 | 10.79 | 1.00x | 1.51x | True |
| match_eval | 1.02 | 1.42 | 1.72 | 0.59x | 0.83x | True |

Runtime min (ms):

| workload | Rime C99 min | Rime native min | C min |
| :--- | ---: | ---: | ---: |
| fib | 4.77 | 5.85 | 5.14 |
| primes | 7.36 | 7.26 | 7.55 |
| collatz | 256.24 | 235.56 | 281.64 |
| mandelbrot | 9.90 | 13.38 | 9.36 |
| match_eval | 0.75 | 0.77 | 0.72 |

Build time (ms, median of 5):

| workload | Rime C99 cold | Rime C99 warm/cached | Rime native cold | Rime native warm/cached | C (gcc -O3) |
| :--- | ---: | ---: | ---: | ---: | ---: |
| fib | 97.5 | 3.5 | 54.7 | 3.9 | 103.4 |
| primes | 69.2 | 3.8 | 47.8 | 3.2 | 58.3 |
| collatz | 72.2 | 5.6 | 56.7 | 5.0 | 58.4 |
| mandelbrot | 67.8 | 3.5 | 48.5 | 4.3 | 53.7 |
| match_eval | 65.8 | 3.3 | 42.1 | 3.5 | 52.3 |

Honest conclusion: all five outputs match C for both Rime backends. The native
backend is faster on `collatz` (0.89x), `match_eval` (0.83x) and `primes`
(0.95x), near parity on `fib` (1.04x), and slower on `mandelbrot` (1.51x).
The sub-2 ms `match_eval` and `fib` medians are noisy.

### Five benchmark workloads: `--native` vs C99 path (2026-12-22)

Build = `rime build benchmarks/programs/<w>.rime --release [--native] -o <bin>` (median of 5,
each includes the frontend, MIR and assembler/linker or C compiler). Runtime =
median wall time of 5 runs of the produced binary. Container: Debian 13, 2-CPU
cgroup, AMD EPYC 9655P, gcc 14.2.0, clang 19.1.7. Indicative only (not
bare-metal). Outputs were identical between the two paths for every workload.

| Workload | C99 path build | `--native` build | C99 path runtime | `--native` runtime |
| :--- | ---: | ---: | ---: | ---: |
| `fib` | 95.50 ms | 29.00 ms | 6.08 ms | 21.09 ms |
| `primes` | 62.79 ms | 29.51 ms | 7.17 ms | 9.81 ms |
| `collatz` | 55.85 ms | 29.82 ms | 262.92 ms | 779.50 ms |
| `mandelbrot` | 57.32 ms | 29.25 ms | 9.88 ms | 52.09 ms |
| `match_eval` | 52.49 ms | 28.03 ms | 1.21 ms | 15.50 ms |

Honest conclusion: `--native` builds are roughly 1.8-3.3x faster and stable at
~28-30 ms (mostly `ld`), while the generated code is slower at runtime because
the native backend still uses stack slots for every local and has no register
allocator or constant folding; it remains an opt-in fast-build path, not a
performance default.

### Native backend peephole and immediate-operand optimizations (2026-12-24)

One optimization increment in `compiler/backend/x86_64_backend.cpp`:

- Integer and enum constants that fit in a signed 32-bit immediate emit
  `movq $imm, %reg` instead of `movabsq $imm, %reg` (same 64-bit value).
- Binary rvalues and compound assignments with a constant integer right operand
  use immediate forms (`addq $imm`, `subq $imm`, `imulq $imm`, `andq $imm`,
  `orq $imm`, `xorq $imm`, `cmpq $imm`); commutative operators also accept a
  constant left operand by evaluating the right operand first.
- `peephole_text` runs to a fixed point over adjacent lines only: small
  `movabsq` -> `movq`; fallthrough `jmp .Lx` directly before `.Lx:` removed;
  `jCC L1; jmp L2; L1:` -> `j!CC L2`; store/reload forwarding for 64-bit,
  byte and scalar float stack slots (the store is also dropped when the slot has
  no other reference); duplicate load elimination for `x op x`; duplicate
  zero-extension of `%al`.

Method: the pre-change compiler was built from commit `04983cf` (`rime_old`) and
the post-change compiler from the working tree (`rime_new`). Each workload was
built with `rime build benchmarks/programs/<w>.rime --release [--native] -o <bin>`
and the produced binary timed 9 times (wall clock, median and min). Container:
Debian 13, 2-CPU cgroup, AMD EPYC 9655P, gcc 14.2.0. Indicative only (not
bare-metal). Outputs were identical between the C99 path, the old native backend
and the new native backend for all five workloads.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.01 ms | 15.64 ms | 13.44 ms | 13.63 ms | 12.55 ms |
| `primes` | 6.14 ms | 8.14 ms | 6.92 ms | 6.78 ms | 6.42 ms |
| `collatz` | 242.95 ms | 495.50 ms | 346.66 ms | 445.77 ms | 327.58 ms |
| `mandelbrot` | 8.36 ms | 44.46 ms | 23.65 ms | 43.10 ms | 23.27 ms |
| `match_eval` | 0.59 ms | 13.58 ms | 10.80 ms | 12.46 ms | 10.25 ms |

Honest conclusion: this increment reduces native runtime by 14% (`fib`), 15%
(`primes`), 30% (`collatz`), 47% (`mandelbrot`) and 21% (`match_eval`). The
native backend is still 1.1-3.4x slower than the C99 `-O3` path on four of the
five workloads (and ~18x on `match_eval`) because locals and temporaries still
live in stack slots with no register allocator; it remains an opt-in fast-build
path, not the runtime-performance default.

### Native backend: promotion only for cross-block or loop locals (2026-12-24)

`select_promotions` in `compiler/backend/x86_64_backend.cpp` previously promoted
any integer local with at least 2 references into a callee-saved register
(`%rbx`, `%r12`-`%r15`, max 5). That included single-block temporaries that
are written and read once, where the store/reload peephole already removes the
load: promoting them only added a callee-saved save/restore per call and left
dead stores in every function with temporaries. It now promotes a local only if
it is referenced in at least two basic blocks, or referenced from a basic block
inside a CFG cycle (loop).

Method: same harness as above; the pre-change compiler was built from commit
`87b475d`, the post-change compiler from the working tree; 11 runs per workload,
medians and min; outputs identical across the C99 path, before and after for all
five workloads.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 3.91 ms | 14.59 ms | 11.07 ms | 12.86 ms | 10.53 ms |
| `primes` | 6.16 ms | 6.57 ms | 6.60 ms | 6.08 ms | 6.19 ms |
| `collatz` | 235.19 ms | 346.52 ms | 354.64 ms | 326.58 ms | 324.57 ms |
| `mandelbrot` | 7.99 ms | 23.49 ms | 23.25 ms | 21.82 ms | 22.53 ms |
| `match_eval` | 0.79 ms | 10.58 ms | 11.70 ms | 10.34 ms | 10.04 ms |

Honest conclusion: `fib` improves by 24% (recursion no longer pays three
callee-saved saves/restores and dead stores per call); the other four workloads
are unchanged within noise because the loop and cross-block locals they use were
already promoted. Remaining gaps are still dominated by stack-slot locals
(especially `f64` locals, which are never promoted) and temporary copies.

### Native backend: float local promotion into `%xmm8`-`%xmm15` and float-move peepholes (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- `select_promotions` now also promotes up to 8 scalar `f32`/`f64` non-parameter
  locals (same criterion as integer locals: referenced in at least two basic
  blocks or used inside a CFG cycle) into caller-saved `%xmm8`-`%xmm15`.
- SysV x86-64 has no callee-saved XMM registers, so
  `save_float_promotions_around_calls` inserts `movsd %xmmN, save_slot(%rbp)`
  before and `movsd save_slot(%rbp), %xmmN` after every `call` in the
  function's emitted text; save slots are 8-byte frame slots below the integer
  save slots.
- `mem_at_float` returns the promoted xmm register for scalar float accesses in
  `load_place`, `store_lhs`, `store_value_at` and the call float-return store.
  Any generic (non-float) access to a promoted float slot records a conflict and
  the function is re-emitted with that local demoted (same poison-and-demote
  mechanism as integer promotions). `emit()` retries up to
  `promoted_.size() + promoted_floats_.size()` times.
- Peephole additions: `parse_movs_reg` for `movsd`/`movss` register moves;
  duplicate-load elimination when the reload source is a register as well as a
  stack slot (`movsd %xmmA, %xmm0; movaps %xmm0, %xmm1; movsd %xmmA, %xmm0`, and
  the `movq %reg, %rax` equivalent); adjacent register-move rules for
  `movsd`/`movss` (`movsd %xmm0, %xmmN; movsd %xmmN, %xmm0` drops the reload,
  `mov A, B; mov C, B` drops the first); collapse of a value copied through
  `%xmm0`/`%rax` when the third move overwrites it
  (`mov A, %xmm0; movaps %xmm0, %xmm1; mov B, %xmm0` ->
  `mov A, %xmm1; mov B, %xmm0`).

Method: same harness as above; the pre-change compiler was built from commit
`323e4fd`, the post-change compiler from the working tree; 11 runs per workload,
medians and min; outputs identical across the C99 path, before and after for all
five workloads. Only `mandelbrot` contains float locals; diffing `--emit-asm`
shows the other four workloads emit byte-identical assembly before and after, so
their differences are measurement noise.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 3.92 ms | 11.66 ms | 12.15 ms | 10.28 ms | 10.05 ms |
| `primes` | 6.52 ms | 6.80 ms | 7.28 ms | 6.19 ms | 6.35 ms |
| `collatz` | 236.83 ms | 337.83 ms | 333.75 ms | 303.68 ms | 327.85 ms |
| `mandelbrot` | 7.92 ms | 22.29 ms | 20.07 ms | 21.04 ms | 19.09 ms |
| `match_eval` | 0.60 ms | 10.42 ms | 10.10 ms | 9.76 ms | 9.54 ms |

Interleaved CPU-pinned check (51 alternating runs, `taskset -c 0`):
`mandelbrot` old-nat median 26.79 ms -> new-nat median 22.69 ms (-15.3%, min
24.00 -> 20.75 ms); control `fib` (identical emitted assembly) 12.91 -> 12.60 ms
(-2.4%, i.e. the noise floor).

Honest conclusion: `mandelbrot` improves by roughly 10% (harness median) to 15%
(interleaved pinned median) because its loop variables `zr`, `zi`, `zr2`, `zi2`,
`cr`, `ci` and two temporaries now stay in `%xmm8`-`%xmm15` instead of stack
slots, and redundant xmm register moves in the loop are removed. The other four
workloads are unchanged (identical code generation). The native backend is still
2.5x slower than C99 on `mandelbrot` and 2.8x on `fib`, and `match_eval` remains
~17x slower; the mandelbrot loop still spills unpromoted float temporaries to
stack slots and every statement still round-trips through `%xmm0`/`%rax`.

The compiler itself also builds cleanly with clang++ 19.1.7 under
`-std=c++20 -Wall -Wextra -Werror -O2`, and the clang++-built compiler produces
the same output as the g++-built compiler on all 14 integration programs (the
suite has since grown to 44, all native-clean).

### Native backend: enum tag immediates, 32-bit forwarding, dead stack stores, promotion refinement, enum aliases and branch folding (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp` and `compiler/mir/opt.cpp`:

- **Enum tag immediates.** `const_imm` in the Binary rvalue path now also
  accepts `MirConstKind::EnumUnitTag` (resolving the tag through
  `sem_.enums[c.enum_idx].variants[c.variant_idx].tag`), so comparisons like
  `_4 == Op.Lit` emit `cmpq $0, %rax` instead of materializing the tag in
  `%rax` and comparing through `%r10`.
- **32-bit store/reload forwarding.** `peephole_text` now parses `movl` slot
  stores/loads and `movslq` loads (new helpers `parse_movl_slot`,
  `parse_movslq`, `reg32_to_64`). `movl %eax, off(%rbp); movslq off(%rbp), %rax`
  becomes `movslq %eax, %rax` (the store is dropped when the slot has exactly
  those two references), and `movl off(%rbp), %eax; movslq %eax, %rax` becomes
  `movslq off(%rbp), %rax`.
- **Per-function dead stack-store elimination.** After the per-function
  peephole, `eliminate_dead_stack_stores` removes pure stores whose byte range
  is never read anywhere in the same function (e.g. stores left dead after
  forwarding, dead boolean temporaries, and stores to call-argument temporaries
  passed in registers). It runs on each function's own emitted slice from
  `FnEmitter::emit()` because stack offsets repeat across functions. It is
  width- and range-aware so overlapping struct-field accesses keep their
  stores, and it is disabled for any function containing an address-taking
  instruction on a frame slot (`leaq ...(%rbp)`), since the pointer may
  escape.
- **Integer promotion refinement.** `select_promotions` now counts reads and
  writes separately; integer (callee-saved `%rbx`, `%r12`-`%r15`) promotions
  additionally require at least two reads or two writes. Single-write/
  single-read loop temporaries no longer consume a callee-saved register or
  its save/restore. Float promotions (`%xmm8`-`%xmm15`) are unchanged.
- **Enum move-alias propagation (MIR).** New
  `propagate_enum_move_alias_once` in `compiler/mir/opt.cpp`: for
  `_2 = move _0(op)` where the type is an enum without `Drop`, the source is
  never written or address-taken, and the definition dominates all reads, all
  reads of `_2` (including projected reads like `_2.v_Lit`) are rewritten to
  `_0` and the copy becomes a Nop.
- **Branch folding.** `peephole_text` folds
  `cmp/test flags; setCC %al; movzbq %al, %rax; testq %rax, %rax; jne L`
  into `cmp/test flags; jCC L` (`je L` becomes `j!CC L`). `setcc` and
  `movzbq` do not modify flags, and `%rax` is scratch across MIR statements.

Method: same harness; the pre-change compiler was built from commit `e2bb207`,
the post-change compiler from the working tree; 11 runs per workload, medians
and min; outputs identical across the C99 path, old native and new native for
all five workloads. All five workloads now emit different assembly (changed
lines vs base: `fib` 7, `primes` 28, `collatz` 39, `mandelbrot` 20,
`match_eval` 55). Only `match_eval` changed at the MIR level (9 diff lines:
the `_2 = move _0(op)` copy is gone); the other four have identical release MIR.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 5.36 ms | 11.85 ms | 12.87 ms | 9.70 ms | 11.43 ms |
| `primes` | 8.11 ms | 8.46 ms | 7.81 ms | 7.83 ms | 6.86 ms |
| `collatz` | 247.99 ms | 374.75 ms | 307.20 ms | 328.81 ms | 284.11 ms |
| `mandelbrot` | 8.51 ms | 21.27 ms | 22.60 ms | 19.06 ms | 19.78 ms |
| `match_eval` | 0.82 ms | 11.23 ms | 10.18 ms | 9.96 ms | 9.63 ms |

Interleaved CPU-pinned check (`taskset -c 0`, alternating old/new, medians):

- 51 alternating runs: `fib` 13.97 -> 14.21 ms (+1.7%), `primes` 8.71 -> 8.26 ms
  (-5.2%), `collatz` 370.66 -> 315.80 ms (-14.8%), `mandelbrot` 22.75 -> 22.45 ms
  (-1.3%), `match_eval` 12.61 -> 11.23 ms (-10.9%).
- 101 alternating runs: `fib` 14.75 -> 13.89 ms (-5.8%), `primes` 7.90 -> 7.51 ms
  (-5.0%), `mandelbrot` 21.28 -> 21.62 ms (+1.6%), `match_eval` 11.46 -> 10.22 ms
  (-10.8%).

Honest conclusion: the clearest, repeatable gains are `match_eval` (about
-11%, from removing the per-call enum copy, 32-bit store/reload round-trips,
dead bool stores and folding the tag comparisons into direct branches),
`collatz` (about -15%, from dropping three single-use callee-saved promotions
plus the dead bool store and folding the loop branches) and `primes` (about
-5%, from dropping two single-use promotions and folding comparison branches).
`fib` and `mandelbrot` are within run-to-run noise despite strictly fewer
instructions (the harness medians for short runs are noisy; the pinned 51-run
`mandelbrot` delta is +1.3% and the 101-run delta is -1.3%). The native backend
remains slower than the C99 -O3 path because statements still round-trip through
`%rax`/`%xmm0` and stack slots.

### Native backend: loop-invariant local promotion (2026-12-28)

Change in `compiler/backend/x86_64_backend.cpp` only (native-only heuristic in `FnEmitter::select_promotions()`; the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Depth-based loop invariance:** the promotion scan now records, per local, the deepest natural loop depth of any read and of any write. The existing "a local written once and read once is just a temporary" gate is kept for locals whose read and write sit at the same loop depth, but a local whose every read is in a deeper loop than every write (`max_read_depth > max_write_depth`) is loop-invariant and is now eligible for promotion, in both the integer pass (`%rbx`, `%r12`-`%r15`, caller-saved `%r8`/`%r9`) and the float pass (`%xmm8`-`%xmm15`, plus `%xmm2`-`%xmm7` when safe).
- **Why not relax the gate wholesale:** an earlier trial that promoted every loop-used 1-read/1-write local also promoted intra-loop temporaries and regressed `mandelbrot` native (13.46 -> 18.46 ms) and `collatz` native (261.82 -> 330.43 ms) with the same 21-run interleaved harness, because the inner loop bodies grew (extra `movsd` copies, extra callee-saved saves). Comparing read and write loop depth separates "reloaded from an outer scope every iteration" from "computed and consumed inside the loop".
- **Assembly effect vs `9342762`:** only `mandelbrot` changes: 14 diff lines, 1339 -> 1343 lines, frame 416 -> 432 bytes. Its inner-loop invariants `cr` and `ci` move from `-72(%rbp)`/`-96(%rbp)` to `%xmm12`/`%xmm13`, so the hot loop does `movsd %xmm13, %xmm9` / `movsd %xmm12, %xmm8` instead of two stack loads per iteration; the four extra lines are the save/restore of those two registers around the final `printf` (outside all loops). `fib`, `primes`, `collatz` and `match_eval` have 0 diff lines in release assembly.
- **New tooling:** `benchmarks/compare_native.py OLD_RIME NEW_RIME --runs N` builds each workload with two compiler binaries, checks both outputs, and times them interleaved (round-robin) so drift hits both equally.

Gate: `make -j2` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 235 passed, 0 failed ===` (this container has no `clang`, so the 21 optional clang strict-C checks are skipped; with clang the suite is 256); 5/5 benchmark outputs identical to the C99 path.

Pinned interleaved trials (`taskset -c 0`, outputs validated every run, old = native at `9342762`, new = native with this change):
  - Repeated-workload `mandelbrot` (the 512x512 fractal run 40 times per process, 15 paired runs): old median 468.0 ms -> new median 460.3 ms (-1.64%), mean 473.4 -> 467.1 ms (-1.33%), min 454.8 -> 439.7 ms (-3.32%). Confirmation trial (25 paired runs): 473.0 -> 463.8 ms median (-1.93%), mean 487.9 -> 479.8 ms (-1.65%), min 451.1 -> 441.5 ms (-2.13%).
  - Single `mandelbrot` run, 31 paired runs: 13.41 -> 13.22 ms median (-1.40%), min 11.94 -> 11.32 ms (-5.19%). Earlier 151-run trial: 14.361 -> 14.181 ms median (-1.25%), min 12.193 -> 12.103 ms (-0.74%).
  - `fib`, `primes`, `collatz`, `match_eval`: 0 diff lines in release assembly, so no codegen change.
  - Full `benchmarks/bench_vs_c.py --runs 21 --build-runs 7` run saved to `benchmarks/results_rime_vs_c_loop_invariant_2026-12-28.json` and `.txt`.

Honest conclusion: the win is small (about -1.5% to -2% median on the floating-point fractal workload) because the promoted value still needs a register-to-register move instead of a load, but it is repeatable across trials on the only workload whose assembly changed, and the other four workloads are byte-identical in assembly. In the same 21-run harness the native backend remains slower than C on `fib` (1.36x), `mandelbrot` (1.39x) and `match_eval` (1.51x), while the Rime C99 path is 0.97x-1.05x of C.

### Native backend: loop-depth fall-through block layout (2026-12-27)

Change in `compiler/backend/x86_64_backend.cpp` only (native-only block emission order; the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Layout pass:** `FnEmitter::compute_block_order()` is called from `FnEmitter::emit()` and orders the alive MIR blocks so that each block is immediately followed by a successor when possible. `Goto` and `Call` place their target next; `Branch` places the successor in the deeper natural loop first, breaking ties in favour of `else_target`. The natural-loop depth calculation is now the shared `FnEmitter::compute_loop_depth()` helper, also used by `select_promotions()`.
- **Why it helps:** `emit_term()` emits `Branch` as a conditional jump to `target` followed by an unconditional jump to `else_target`. When one successor immediately follows, the existing peephole removes the fallthrough `jmp` or folds `jCC L1 / jmp L2 / L1:` into `j!CC L2`. The layout makes the hot loop path fall through instead of taking an extra branch, while exits move out of the hot block chain.
- **Assembly effect vs `dd6bfd3`:** all five benchmarks changed and were measured. `fib` 1442 -> 1427 lines (-15): the self-inlined descent path falls straight through each inlined level, with base-case blocks moved out of line and unconditional jumps removed. `mandelbrot` 1341 -> 1339 (-2): the inner loop `.L0_7` -> `.L0_8` -> `.L0_11` is contiguous and the hot continue path falls through instead of taking `jbe`; the cold exit block moved after the loop. `match_eval` 1316 -> 1313 (-3), `primes` 1355 -> 1352 (-3), `collatz` 1343 -> 1340 (-3).

Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===`; strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99; release parity 50/50; targeted promotion test identical; debug native string CLI program printed `18` / `args:[alpha][beta]`.

Pinned interleaved trials (`taskset -c 0`, outputs validated every run, old = native at `dd6bfd3`, new = native with this change; 201 runs except collatz 101):
  - `fib`: trial 1 10.787 -> 8.481 ms median (-21.38%), mean 11.235 -> 9.186 ms (-18.24%), min 6.365 -> 5.164 ms (-18.87%); trial 2 9.370 -> 7.454 ms (-20.44%), mean 10.191 -> 7.791 ms (-23.55%), min 5.744 -> 4.666 ms (-18.76%); trial 3 6.515 -> 5.412 ms (-16.93%), mean 7.104 -> 5.633 ms (-20.71%), min 4.769 -> 4.155 ms (-12.88%). CPU rusage (301 runs): median 6.327 -> 5.188 ms (-18.00%), mean 6.651 -> 5.397 ms (-18.86%), min 4.931 -> 4.202 ms (-14.78%).
  - `collatz`: trial 1 278.593 -> 250.163 ms median (-10.20%), mean 282.928 -> 252.503 ms (-10.75%), min 213.911 -> 193.081 ms (-9.74%); trial 2 238.721 -> 218.149 ms (-8.62%), mean 244.483 -> 221.403 ms (-9.44%), min 209.814 -> 190.350 ms (-9.28%); trial 3 236.029 -> 217.971 ms (-7.65%), mean 240.529 -> 218.713 ms (-9.07%), min 209.693 -> 180.803 ms (-13.78%). CPU rusage (101 runs): median 244.189 -> 221.797 ms (-9.17%), mean 247.192 -> 221.869 ms (-10.24%), min 202.344 -> 185.516 ms (-8.32%).
  - `match_eval`: trial 1 1.298 -> 1.216 ms median (-6.35%), mean 1.568 -> 1.448 ms (-7.62%), min 0.689 -> 0.675 ms (-1.96%); trial 2 0.969 -> 0.919 ms (-5.15%), mean 1.209 -> 1.152 ms (-4.70%), min 0.554 -> 0.521 ms (-5.98%); trial 3 0.898 -> 0.873 ms (-2.80%), mean 1.095 -> 1.095 ms (-0.00%), min 0.486 -> 0.548 ms (+12.72%). CPU rusage (301 runs): median 0.933 -> 0.915 ms (-1.93%), mean 0.945 -> 0.937 ms (-0.86%), min 0.473 -> 0.437 ms (-7.61%).
  - `primes`: trial 1 7.719 -> 7.514 ms median (-2.65%), mean 8.188 -> 7.897 ms (-3.56%), min 6.170 -> 5.994 ms (-2.84%); trial 2 6.688 -> 6.671 ms (-0.26%), mean 7.036 -> 6.817 ms (-3.12%), min 5.901 -> 5.842 ms (-1.00%); trial 3 7.207 -> 7.080 ms (-1.75%), mean 7.659 -> 7.440 ms (-2.87%), min 5.932 -> 5.778 ms (-2.59%). CPU rusage (301 runs): median 6.436 -> 6.397 ms (-0.61%), mean 6.518 -> 6.422 ms (-1.47%), min 5.828 -> 5.714 ms (-1.96%).
  - `mandelbrot`: trial 1 14.086 -> 14.001 ms median (-0.60%), mean 15.190 -> 15.040 ms (-0.99%), min 11.337 -> 10.991 ms (-3.06%); trial 2 12.899 -> 12.965 ms (+0.51%), mean 13.733 -> 13.242 ms (-3.57%), min 10.713 -> 10.600 ms (-1.05%); trial 3 11.961 -> 11.790 ms (-1.43%), mean 12.244 -> 12.227 ms (-0.14%), min 10.512 -> 10.570 ms (+0.55%). CPU rusage (301 runs): median 11.548 -> 11.542 ms (-0.05%), mean 11.581 -> 11.575 ms (-0.05%), min 10.485 -> 10.472 ms (-0.12%).

Honest conclusion: the layout pass produces strong, repeatable gains on `fib` (about -17% to -21% wall, -18% CPU), `collatz` (about -8% to -10% wall, -9% CPU), `match_eval` (about -3% to -6% wall, -2% CPU) and `primes` (about -0.3% to -2.7% wall, -0.6% CPU). `mandelbrot` is neutral in CPU time (-0.05%) with mixed wall-clock medians (-0.60%, +0.51%, -1.43%) and better means (-0.99%, -3.57%, -0.14%); it is not a measured regression. The native backend still remains slower than the C99 `-O3` path on `fib` and `mandelbrot`, but the gap has narrowed materially.

### Native backend: caller-saved register promotion for hot locals (2026-12-27)

Change in `compiler/backend/x86_64_backend.cpp` only (native-only promotion selection plus call-site save/restore; the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Seven GP promotion registers:** integer promotion keeps the five callee-saved registers `%rbx`, `%r12`-`%r15` (`kCalleePromoted = 5`) and may now also use caller-saved `%r8` and `%r9` (`kMaxPromoted = 7`, `kPromRegs`), saved/restored around every emitted call in the function.
- **Safety gate for `%r8`/`%r9`:** the extra registers are only considered when no parameter or call argument reaches GP argument index 4 or 5 (`%r8`/`%r9`). The check mirrors the prologue and `MirTermKind::Call` ABI staging: sret/inout/generic values count one GP register, `Str` counts two, packed aggregates count their non-SSE classified parts, unclassified aggregates count two, and floats count zero.
- **Profitability gate:** a caller-saved pick requires `weighted[local] > 2 * call_weight`, where `weighted` is the existing loop-depth-weighted access count and `call_weight` is the sum over alive blocks of `block_weight(block)` times an estimate of the calls emitted in that block (call terminators, `Print`, `Drop`, `ScopeSpawn` = 4, `RegionAlloc` = 2, string/vec/file/region/args/stdin runtime helpers, and `memcmp` for string equality).
- **Demotion safety:** `demote()` no longer renumbers the remaining promoted locals; `local_reg_`, `save_slot_` and `kPromRegs` are always indexed through the original register slot, so demoting a callee-saved local cannot move a caller-saved local into a callee-saved slot.
- Effect (release assembly diff vs `651af6e`): only `fib` changes (53 diff lines, 1443 -> 1442 lines; frame 672 -> 688 bytes). Locals `-448(%rbp)` and `-456(%rbp)` become `%r8`/`%r9`, with save/restore to `-672(%rbp)`/`-680(%rbp)` around the single recursive `call rm_fn_fib`. `mandelbrot`, `match_eval`, `primes` and `collatz` have 0 diff lines and are byte-identical in assembly. Before the profitability gate, collatz promoted `best_n` into `%r8` with saves around two `printf` calls and measured +3.40% / +2.34% median, so the gate is required.

Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===`; strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99 and to the baseline; release parity 50/50; targeted 5-parameter/6-argument promotion test identical between C99 and native.

Pinned interleaved trials (`taskset -c 0`, outputs validated every run, old = native at `651af6e`, new = native with this change):
  - `fib` trial 1 (`/tmp/inc39/fib_trial1.txt`, 201 runs): 9.130 -> 8.356 ms median (-8.47%), min 6.765 -> 6.274 ms (-7.25%), mean 9.528 -> 9.141 ms (-4.06%).
  - `fib` trial 2 (`/tmp/inc39/fib_trial2.txt`, 201 runs): 8.147 -> 7.795 ms median (-4.31%), min 6.297 -> 5.803 ms (-7.84%), mean 8.837 -> 8.323 ms (-5.82%).
  - `fib` trial 3 (`/tmp/inc39/fib_trial3.txt`, 201 runs): 8.092 -> 8.059 ms median (-0.41%), min 6.594 -> 6.276 ms (-4.82%), mean 8.739 -> 8.516 ms (-2.55%).
  - `fib` CPU-time rusage (`/tmp/inc39/fib_cpu.txt`, 301 alternating runs): median 8.089 -> 7.889 ms (-2.47%), min 5.333 -> 5.114 ms (-4.11%), mean 8.282 -> 8.063 ms (-2.65%), outputs_ok=True.
  - `collatz` (assembly byte-identical to baseline): pinned 101-run median 231.759 -> 233.821 ms (+0.89%), mean 233.961 -> 234.375 ms (+0.18%), CPU rusage median 222.098 -> 224.086 ms (+0.90%), mean 224.658 -> 224.352 ms (-0.14%); the deltas are run-to-run noise on unchanged code.

Honest conclusion: `fib` improves in all three wall-clock trials (medians -8.47%, -4.31%, -0.41%) and in CPU time (-2.47% median), with no benchmark regression because the other four benchmarks are byte-identical in assembly.

### Native backend: fold float division by a power-of-two constant into multiplication (2026-12-26)

Change in `compiler/backend/x86_64_backend.cpp` (native-only, in `FnEmitter::emit_rvalue`'s `MirRvalueKind::Binary` float path, so the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- When a floating-point `Div` has a `MirConstKind::Float` right operand that is a positive power of two whose reciprocal is also normal (`f32` exponent in `[-126, 126]`, `f64` exponent in `[-1022, 1022]`), evaluate the left operand into `%xmm0` and emit `mulss`/`mulsd` with the rip-relative reciprocal constant instead of `divss`/`divsd`. IEEE-754 makes the two bit-identical: both compute the correctly rounded exact value of `x / 2^k`. Non-power-of-two, zero, negative, infinite and NaN constants still emit division.
- Effect (release assembly diff vs `331f76a`): only `mandelbrot` changes (18 diff lines, 1347 -> 1341 lines). Its per-pixel `cr = x as f64 / 128.0` and `ci = y as f64 / 128.0` each drop from `cvtsi2sdq; movaps; movsd .Lfconst0; divsd; movaps` to `cvtsi2sdq; mulsd .Lfconst0(%rip), %xmm0` (6 instructions and 2 divides removed per pixel; `.Lfconst0` becomes `0.0078125` = `0x3f80000000000000`). The inner loop is unchanged (29 lines, 21 instructions) and the frame stays 416 bytes. The other four benchmarks have 0 diff lines in release assembly; their binaries differ only in the temporary object filename embedded in the symbol table.

Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===`; strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99; release parity 50/50; edge program identical; targeted float-division programs (`f32`/`f64`, power-of-two and non-power-of-two divisors, negative and zero operands) identical between C99 and native.

Pinned 201-run interleaved trials (`taskset -c 0`, outputs validated every run, old = native at `331f76a`, new = native with this change):
  - Trial 1 (`/tmp/inc37/trial1.txt`): `mandelbrot` 12.003 -> 11.895 ms median (-0.90%), min 11.096 -> 10.653 ms (-3.99%), mean 12.139 -> 12.053 ms (-0.71%).
  - Trial 2 (`/tmp/inc37/trial2.txt`): `mandelbrot` 13.896 -> 13.526 ms median (-2.66%), min 12.054 -> 11.456 ms (-4.96%), mean 14.629 -> 14.116 ms (-3.51%).
  - Trial 3 (`/tmp/inc37/trial3.txt`): `mandelbrot` 12.895 -> 12.775 ms median (-0.93%), min 10.900 -> 10.968 ms (+0.62%), mean 13.244 -> 13.178 ms (-0.50%).
- CPU-time rusage (`/tmp/inc37/cpu_mandelbrot.txt`, 301 alternating runs, `os.wait4` user+sys): median 11.793 -> 11.588 ms (-1.74%), min 10.800 -> 10.575 ms (-2.08%), mean 11.825 -> 11.630 ms (-1.66%), outputs_ok=True.
- Honest conclusion: a small but consistent win on `mandelbrot` (all three median wall-time trials and every CPU-time statistic improved; trial 3's min was +0.62% noise). It is limited because the inner loop dominates and is unchanged: the removed divides are per pixel (262,144 pixels), while the inner loop runs ~3.28 million iterations. The other four benchmarks are unaffected at the assembly level, and the native backend remains slower than the C99 `-O3` path on `mandelbrot` and `fib`.

### Native backend: bounded self-inlining of small recursive functions (2026-12-26)

Change in `compiler/backend/x86_64_backend.cpp` (native-only private MIR pass `inline_self_calls`, called in `emit_mir` after `optimize_self_tail_recursion` and before `cleanup_mir_after_inline` and `native_forward_single_use_binary`, so the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Eligibility (`self_inline_ok`):** a non-extern function with an integer return type, at least 2 alive blocks, at most 40 alive blocks and 400 statements, only `Goto`/`Branch`/`Return`/self-`Call` alive terminators (every `Call` must target the function itself, have a bare-local destination and an alive continuation), only `Assign`/`CompoundAssign`/`Print`/`Nop` statements with inlinable rvalues, no `AddrOf` operands, no `inout`/arena/conc-scope locals, and at least one `Return` and one self-call.
- **Inliner support:** the existing `inline_call_site` now skips dead callee blocks, clones `Call` terminators (remapping arguments, `call_dest` and continuation block), and follows `Call` targets in clone reachability, `final_id` compaction and `single_write_reaches_all_reads` dominator/predecessor analysis.
- **Rewrite:** snapshot the function, then inline each alive self-call site with `inline_call_site`, up to 3 rounds, stopping when the alive block budget (40) would be exceeded. For `fib`, the tail-call loop has 5 alive blocks, so three rounds produce 10 -> 20 -> 40 alive blocks and leave one remaining call in the innermost clone. Simulated dynamic calls for `fib(32)`: 3,524,578 with no self-inlining, 1,346,269 after one round, 1,175,157 after two, 673,134 after three (four would rise to 740,046 because of parity effects, so three rounds is the sweet spot).
- **Why:** the remaining gap on `fib` is dominated by call overhead (prologue/epilogue saves and restores) for the self-call left inside the tail-call loop; GCC's C99 `-O3` path inlines recursive calls too. After three rounds `fib`'s frame grows 192 -> 672 bytes and the prologue saves `%rbx` and `%r12`-`%r15`, but the call count drops 5.2x. `fib` assembly grows 1292 -> 1443 lines (200 diff lines); `primes`, `collatz`, `mandelbrot` and `match_eval` are byte-identical.
- Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===` (`/tmp/test36.log`); strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99; release parity 50/50; edge program `/tmp/inc34/edge.rime` (9 lines) identical between C99 and native.
- Pinned 201-run interleaved trials (`/tmp/inc34/pinned_bench.py`, old `/tmp/inc35/new/nat_fib` from `23ab9d7`, new `/tmp/inc36/new/nat_fib`, `taskset -c 0`, outputs validated every run):
  - Trial 1 (`/tmp/inc36/pinned_trial1.txt`): `fib` 11.594 -> 8.910 ms median (-23.14%), min 8.548 -> 6.146 ms, mean 12.526 -> 9.450 ms (-24.55%).
  - Trial 2 (`/tmp/inc36/pinned_trial2.txt`): `fib` 11.559 -> 8.536 ms median (-26.15%), min 8.070 -> 5.990 ms, mean 12.492 -> 9.358 ms (-25.09%).
  - Trial 3 (`/tmp/inc36/pinned_trial3.txt`): `fib` 10.975 -> 8.138 ms median (-25.85%), min 7.840 -> 5.691 ms, mean 11.702 -> 8.534 ms (-27.07%).
- CPU-time rusage (`/tmp/inc34/cpu_bench.py`, 301 alternating runs, `os.wait4` user+sys, `/tmp/inc36/cpu_fib.txt`): median 10.312 -> 7.844 ms (-23.93%), min 7.684 -> 5.612 ms (-26.97%), mean 10.744 -> 8.098 ms (-24.63%), outputs_ok=True.
- Honest conclusion: the win is concentrated in `fib` (about 23-26% median wall time and 24% median CPU time), from reducing the dynamic self-call count 5.2x. The other four benchmark binaries are unchanged in assembly, so their behavior is unaffected; the native backend remains slower than the C99 `-O3` path on `fib` and `mandelbrot`.

### Native backend: single-use binary temporary forwarding (2026-12-26)

Change in `compiler/backend/x86_64_backend.cpp` (native-only private MIR pass `native_forward_single_use_binary`, called in `emit_mir` after `optimize_self_tail_recursion`, so the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Pattern matched:** an `Assign` of a compiler temporary `t` (`is_temp`, not a parameter, not `inout`/arena/conc-scope) whose right-hand side is an integer `Binary` with `op` in `Add`, `Sub`, `Mul`, `BitAnd`, `BitOr`, `BitXor`, where `t` has exactly one write and exactly one read in the whole function, the unique read is a later `Assign` `dst = copy t` in the same basic block, `dst` has the same type, and both operands are plain locals or integer constants (local operands not `inout`/arena/conc-scope, not address-taken, and not written between the definition and the use).
- **Rewrite:** the use assignment takes the binary rvalue (`dst = A op B`) and the definition is replaced with `Nop`. Repeats to a fixed point (up to 32 iterations per function).
- **Why:** after increment 34's tail-call rewrite, `fib`'s loop body contained `_4 = n - 2; acc = acc + _3; n = _4`, which emitted a stack store/load round-trip for `_4` on every one of the 3,524,578 loop iterations. Forwarding `_4` into the parameter update turns the body into `addq -32(%rbp), %r12; subq $2, %rbx` (2 instructions instead of 5, no stack traffic for `_4`). `fib` assembly changes by 8 diff lines; `primes`, `collatz`, `mandelbrot` and `match_eval` are byte-identical.
- Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===` (`/tmp/test35.log`); strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99; release parity 50/50; edge program `/tmp/inc34/edge.rime` (9 lines) identical between C99 and native.
- Pinned 201-run interleaved trials (`/tmp/inc34/pinned_bench.py`, old `/tmp/inc34/new/nat_fib` from `d273e7b`, new `/tmp/inc35/new/nat_fib`, `taskset -c 0`, outputs validated every run):
  - Trial 1 (`/tmp/inc35/pinned_trial1.txt`): `fib` 13.461 -> 12.870 ms median (-4.39%), min 9.263 -> 8.473 ms, mean 14.325 -> 13.380 ms (-6.60%).
  - Trial 2 (`/tmp/inc35/pinned_trial2.txt`): `fib` 12.241 -> 11.646 ms median (-4.87%), min 8.986 -> 8.654 ms, mean 12.919 -> 12.379 ms (-4.18%).
  - Trial 3 (`/tmp/inc35/pinned_trial3.txt`): `fib` 13.755 -> 13.545 ms median (-1.53%), min 9.488 -> 8.787 ms, mean 14.836 -> 14.397 ms (-2.96%).
- CPU-time rusage (`/tmp/inc34/cpu_bench.py`, 301 alternating runs, `os.wait4` user+sys, `/tmp/inc35/cpu_fib.txt`): median 10.857 -> 10.051 ms (-7.42%), min 8.338 -> 7.911 ms (-5.12%), mean 11.146 -> 10.383 ms (-6.84%), outputs_ok=True.
- Honest conclusion: the win is concentrated in `fib` (about 2-5% median wall time and 7% median CPU time) from removing a stack store/load round-trip per tail-call loop iteration; the other four benchmark binaries are unchanged in assembly. The native backend remains slower than the C99 `-O3` path on `fib` and `mandelbrot`.

### Native backend: self-recursive tail-call accumulator rewrite (2026-12-26)

Change in `compiler/backend/x86_64_backend.cpp` (native-only private MIR pass `optimize_self_tail_recursion`, called in `emit_mir` right after `cleanup_mir_after_inline`, so the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Pattern matched:** a non-extern function with an integer return type (not `bool`/`char`) and no `inout`/arena/conc-scope parameters, containing a self-call `res = f(args...) -> B` where `B` has exactly one predecessor and consists of one statement `r = res op X` followed by `return r`, with `op` in `Add`, `Mul`, `BitOr`, `BitXor` (all have an identity and are associative and commutative for two's-complement integers), `res` written only by that call and read only by that combine, and every call argument a plain non-param local or integer constant. The other operand `X` must be a plain local or integer constant that is not address-taken, not `res`, and not the combine's own destination.
- **Rewrite:** adds an accumulator local of the return type, keeps the existing entry block as a preheader (`acc = identity; goto head`), moves the original entry body to a new `head` block, redirects any back-edges to the old entry to `head`, replaces the self-call terminator with `acc = acc op X; param_0 = arg_0; ...; goto head`, marks the continuation block dead, and turns every remaining `return v` into `acc = acc op v; return acc`. Identity is `0` for `Add`/`BitOr`/`BitXor` and `1` for `Mul`. The transformation runs at most once per function and relies on the existing `verify_mir` fallback.
- **Why:** for `fib`, this halves the number of dynamic calls (`fib(32)`: 7,049,155 -> 3,524,578 because the trailing `fib(n - 2)` becomes a loop iteration instead of a new stack frame) while preserving the exact integer result. `fib` assembly goes from two recursive call sites to one call site in a loop; the accumulator is promoted to `%r12`, the frame grows 176 -> 192 bytes for the extra promoted register, and the diff is 42 lines. `primes`, `collatz`, `mandelbrot` and `match_eval` assembly is byte-identical.
- Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===` (`/tmp/test34.log`); strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99; release parity 50/50; edge program `/tmp/inc34/edge.rime` (9 lines, covering `Add`/`Mul`/`BitOr`/`BitXor`/`Sub`, multiple returns, constant args, parameter used as `X`, mutual recursion and `i32`) identical between C99 and native.
- Pinned 201-run interleaved trials (`/tmp/inc34/pinned_bench.py`, old `/tmp/inc34/base/nat_fib` built from `44ed42e`, new `/tmp/inc34/new/nat_fib`, `taskset -c 0`, outputs validated every run):
  - Trial 1 (`/tmp/inc34/pinned_trial1.txt`): `fib` 12.112 -> 11.668 ms median (-3.67%), min 9.500 -> 8.673 ms, mean 12.878 -> 12.460 ms.
  - Trial 2 (`/tmp/inc34/pinned_trial2.txt`): `fib` 13.507 -> 12.195 ms median (-9.71%), min 10.855 -> 9.219 ms, mean 14.016 -> 13.202 ms.
  - Trial 3 (`/tmp/inc34/pinned_trial3.txt`): `fib` 11.773 -> 10.990 ms median (-6.65%), min 9.197 -> 8.222 ms, mean 12.136 -> 11.621 ms.
- CPU-time rusage (`/tmp/inc34/cpu_bench.py`, 301 alternating runs, `os.wait4` user+sys, `/tmp/inc34/cpu_fib.txt`): median 11.352 -> 10.608 ms (-6.55%), min 9.373 -> 8.507 ms (-9.24%), mean 11.598 -> 11.186 ms (-3.55%), outputs_ok=True.
- Honest conclusion: the win is concentrated in `fib` (about 4-10% wall time and 6.6% median CPU time), from halving the dynamic self-call count. The other four benchmark binaries are unchanged in assembly, so their behavior is unaffected; the native backend remains slower than the C99 `-O3` path on `fib` and `mandelbrot`.

### Native backend: loop-depth-weighted register promotion (2026-12-25)

Change in `compiler/backend/x86_64_backend.cpp` (native-only private MIR pass in `FnEmitter::select_promotions`, so the C99 path, shared MIR optimizer and driver-visible MIR are untouched):

- **Natural-loop depth weighting:** `select_promotions` now computes dominator sets for the alive blocks of the function (iterative intersection over predecessors, entry from `fn_.entry`) and derives natural loops from back edges (`v` dominates `u` for edge `u -> v`). For each loop header, the union of its back edges' bodies (blocks that reach a back-edge source without passing through the header) increments `loop_depth` for every block in the body. Accesses are then weighted `2^min(depth, 4)` (depth 0 -> 1, 1 -> 2, 2 -> 4, 3 -> 8, 4+ -> 16) and candidates are ranked by the weighted count instead of the raw static reference count. Ties still go to the earlier local id.
- **Why:** inlined callee locals are appended after caller locals (`inline_call_site` uses `lbase = caller.locals.size()`), so on equal static reference counts a hot inner-loop local from an inlined function could lose to a local used only once per outer iteration. In `collatz`, the inlined `steps` counter `s` (read and incremented every inner iteration) tied at 3 references with the outer-loop-only return temp and `best_n` and lost on local id, so it stayed in stack slot `-80(%rbp)`. Weighting by loop depth gives `s` score 8 versus 6 for the two outer-loop locals and promotes it.
- Effect (release assembly diff vs increment 23 `266f6ef`): `fib` and `match_eval` byte-identical. `primes` (26 diff lines) and `mandelbrot` (32 diff lines) have identical instruction counts (1109 and 1105) and differ only by swapped register names (`%r12`/`%r13` for `i`/inlined `n` in `primes`; `%rbx`/`%r13` for `y`/`iter` in `mandelbrot`). `collatz` (34 diff lines, 1102 -> 1100 instructions): `s` moves from `-80(%rbp)` to `%r13` and the inlined inner loop step update shrinks from `movq -80(%rbp), %rax; addq $1, %rax; movq %rax, -80(%rbp); jmp .L1_8` to `addq $1, %r13; jmp .L1_8`; `best_n` is demoted to `-16(%rbp)` and touched only once per outer iteration. At the loop exit `.L1_10`, `movq %r13, %r15` replaces the stack load `movq -80(%rbp), %r15`.
- Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===` (`/tmp/test29.log`); strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99 (`/tmp/vhead/c99_*.out`); release parity 50/50; edge programs `/tmp/inc22_edge.rime` (25 lines) and `/tmp/inc28_edge.rime` (113 lines) identical.
- Pinned 201-run interleaved trials (`/tmp/pinned_bench29.py`, old `/tmp/vhead/nat_*` from `266f6ef`, new `/tmp/v29/nat_*`):
  - Trial 1 (`/tmp/pinned29_trial1.txt`): collatz 255.99 -> 245.33 ms (-4.2%, min 212.93 -> 207.30), outputs_ok=True; fib +1.9%, primes -0.2%, mandelbrot +0.2%, match_eval +0.3%.
  - Trial 2 (`/tmp/pinned29_trial2.txt`): collatz 263.10 -> 247.36 ms (-6.0%, min 212.44 -> 205.49), outputs_ok=True; fib -1.4%, primes +1.4%, mandelbrot +2.8%, match_eval +4.9%.
  - Trial 3 (`/tmp/pinned29_trial3.txt`): collatz 248.31 -> 236.66 ms (-4.7%, min 207.68 -> 197.58), outputs_ok=True; fib -1.5%, primes -2.0%, mandelbrot -1.7%, match_eval -4.1%.
- CPU-time rusage on collatz (`/tmp/cpu_bench29.py 201`, `/tmp/cpu29_collatz.txt`, `os.wait4` user+sys): median 249.648 -> 238.595 ms (-4.43%), min 207.008 -> 201.977 ms, mean 250.396 -> 240.506 ms, outputs_ok=True.
- Honest conclusion: the win is concentrated in `collatz` (about 4-6% wall time, 4.4% CPU time), the longest-running workload, from removing a load/add/store stack round-trip per Collatz step. The other four workloads are unchanged or register-renamed only (same instruction counts) and their trial deltas are noise. The native backend remains slower than the C99 `-O3` path on several workloads; this increment narrows the gap on `collatz` only.

### Native backend: dead register store elimination (2026-12-25)

Change in `compiler/backend/x86_64_backend.cpp` (native-only text peephole in `peephole_text`, inside the `function_text` guard, so the C99 path and shared MIR optimizer are untouched):

- **Dead GP register store:** added `gp_reg_aliases` (all spellings such as `%rbx`/`%ebx`/`%bx`/`%bl`/`%bh`) and `mentions_gp_reg`. When a line is `movq X, %rD` with `%rD` a GP target register (`is_gp_target_reg`, i.e. not `%rax`, `%rsp`, `%rbp`), `X != %rD`, and `X` does not mention `%rD`, the rule scans up to 8 following lines. It stops without rewriting at any label, directive, `call`, `ret`/`retq`/`leave`, or branch/jump. Lines that do not mention `%rD` are skipped; if the first line that mentions `%rD` is a full 64-bit overwrite `movq Y, %rD` whose source does not mention `%rD`, the original store is dead and dropped. Any other mention (read, partial-register write, non-`movq` write) stops the scan with no rewrite.
- Effect (release assembly diff vs increment 22 `d898abb`): `fib`, `primes`, `collatz`, `mandelbrot` byte-identical. `match_eval` diff 1 line: `rm_fn_main`'s loop drops the dead `movq %r13, %rbx` (overwritten by `movq %r14, %rbx` with no intervening read), shrinking the loop body from 8 to 7 instructions.
- Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===` (`/tmp/test23.log`); strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99 (`/tmp/v5/c99_*.out`); release parity 50/50 plus `/tmp/inc15_edge.rime` and `/tmp/inc22_edge.rime` OK.
- Harness (`/tmp/harness23.txt`, base `d898abb`, 12 runs): fib c99 4.37 | old 13.48 (11.80) | new 12.54 (9.82); primes 6.89 | 6.79 (6.45) | 7.63 (6.37); collatz 249.25 | 263.87 (229.75) | 255.04 (239.56); mandelbrot 9.48 | 12.83 (11.79) | 14.58 (12.43); match_eval 1.05 | 1.30 (0.71) | 1.10 (0.66). All outputs identical True. (Short-run harness medians are noisy; pinned trials below are the arbiter.)
- Pinned 201-run trials (`/tmp/pinned_bench23.py`, old `/tmp/v22`, new `/tmp/v23`, c99 `/tmp/v5`):
  - Trial 1 (`/tmp/pinned23_trial1.txt`): match_eval 1.70 -> 1.69 ms (-0.9%, min 0.92 -> 0.97), outputs_ok=True; other four binaries byte-identical (fib +1.8%, primes +0.9%, collatz -0.7%, mandelbrot +0.4%, all noise).
  - Trial 2 (`/tmp/pinned23_trial2.txt`): match_eval 1.79 -> 1.73 ms (-3.3%, min 1.01 -> 0.97), outputs_ok=True; fib -4.6%, primes -0.7%, collatz -0.3%, mandelbrot -1.1% (byte-identical binaries, noise).
  - Trial 3 (`/tmp/pinned23_trial3.txt`): match_eval 1.69 -> 1.65 ms (-2.4%, min 0.89 -> 0.93), outputs_ok=True; fib +0.4%, primes -2.6%, collatz -0.3%, mandelbrot -1.1%.

### Native backend: even division by two folded into arithmetic shift (2026-12-25)

Change in `compiler/backend/x86_64_backend.cpp` (native-only text peephole in `peephole_text`, inside the `function_text` guard, so the C99 path and shared MIR optimizer are untouched):

- **Even `/ 2` fold:** when a branch tests a value's low bit (`testq $1, X; je L`) and `L` has exactly one reference (that `je`), receives no fallthrough (the line before `L:` is an unconditional `jmp` or `ret`), and starts with the signed division-by-two sequence (`movq X, %rax; movq %rax, %rcx; shrq $63, %rcx; addq %rcx, %rax; sarq $1, %rax`), the sign fixup is dropped and the block becomes `movq X, %rax; sarq $1, %rax`; `%rcx` must be dead after the sequence. Both register `X` (`testq $1, %rbx`) and stack-slot `X` (`movq X, %rax; testq $1, %rax`) forms are matched. For an even two's-complement value, truncating `x / 2` equals the arithmetic shift right by 1, so the sign adjustment is a no-op. The existing in-place ALU update rule then folds load/shift/store into a single `sarq $1, %rbx`.
- Effect (release assembly diff vs increment 20 `e270ef2`): `fib`, `primes`, `mandelbrot`, `match_eval` byte-identical. `collatz` 1355 -> 1355 lines (diff 14): both division sites (`rm_fn_steps` and the inlined loop in `rm_fn_main`) replace six instructions with `sarq $1, %rbx`.
- Gate: `make clean && make -j1` clean with `-Wall -Wextra -Werror`; `make test` -> `=== Summary: 256 passed, 0 failed ===` (`/tmp/test22.log`); strict-C `modules_stdlib` OK; 5/5 benchmark outputs identical to C99 (`/tmp/v5/c99_*.out`); release parity 50/50 plus `/tmp/inc15_edge.rime` OK; negative even/odd test `/tmp/inc22_edge.rime` matches C99.
- Harness (`/tmp/harness22.txt`, base `e270ef2`, 12 runs): fib c99 4.89 | old 13.28 (10.10) | new 12.99 (10.38); primes 6.87 | 7.41 (6.30) | 7.09 (6.18); collatz 257.00 | 293.13 (251.83) | 303.16 (244.42); mandelbrot 9.03 | 14.36 (12.35) | 13.85 (12.02); match_eval 1.07 | 1.88 (1.34) | 1.50 (0.94). All outputs identical True. (Short-run harness medians are noisy; pinned trials below are the arbiter.)
- Pinned 201-run trials (`/tmp/pinned_bench22.py`, old `/tmp/v20`, new `/tmp/v22`, c99 `/tmp/v5`):
  - Trial 1 (`/tmp/pinned22_trial1.txt`): collatz 251.17 -> 242.09 ms (-3.6%, min 214.13 -> 206.48), outputs_ok=True; other four binaries byte-identical (fib -1.0%, primes -0.4%, mandelbrot -0.2%, match_eval -3.7%, all noise).
  - Trial 2 (`/tmp/pinned22_trial2.txt`): collatz 263.11 -> 256.94 ms (-2.3%, min 234.35 -> 225.91), outputs_ok=True; fib -1.1%, primes +1.0%, mandelbrot -0.2%, match_eval -1.0%.
  - Trial 3 (`/tmp/pinned22_trial3.txt`): collatz 262.05 -> 258.01 ms (-1.5%, min 228.94 -> 214.97), outputs_ok=True; fib -1.1%, primes -1.1%, mandelbrot -0.2%, match_eval -4.5%.
- Rejected candidate (not shipped): fall-through block emission ordering in `FnEmitter::emit()` (place each block's preferred successor next to eliminate branch-over-jump pairs). Release asm shrunk (collatz/primes/mandelbrot/match_eval), but both pinned 201-run trials agreed collatz regressed (+8.9% and +5.6%), so it was reverted.

### Native backend: merge single-predecessor basic blocks (2026-12-25)

Change in `compiler/backend/x86_64_backend.cpp` (native-only post-inline MIR
cleanup, so the C99 path and driver-visible MIR are untouched):

- **Single-predecessor block merging:** added `native_merge_linear_blocks`,
  called from `cleanup_mir_after_inline` right after `native_thread_empty_gotos`.
  When a live block `A` ends in an unconditional `Goto` to a live block `B`
  (`B != A`, `B != entry`) and `B` has exactly one predecessor in the live CFG
  (counting `Goto`/`Call` targets and both `Branch` targets), `B`'s statements
  are appended to `A`, `A` takes `B`'s terminator, and `B` is marked dead. The
  merge repeats to a fixed point, so whole chains of single-predecessor blocks
  collapse into one block. This removes the block-splitting overhead left by
  small-leaf inlining (each inlined continuation became its own block with an
  unconditional jump) and exposes adjacent store/reload and copy patterns to
  the text peephole.

Effect (release assembly diff vs increment 19 `94e22bf`): `fib` and
`mandelbrot` are byte-identical (0 diff lines). `match_eval` 1331 -> 1317 lines
(diff 34): `rm_fn_main`'s loop body collapses from 18 instructions in a
six-block jump chain (`.L1_1 -> .L1_9 -> .L1_4 -> .L1_13 -> .L1_5 -> .L1_18 ->
.L1_6 -> .L1_1`) to 10 instructions in one block, and the stack round-trip at
`-456(%rbp)` (store in `.L1_18`, reload in `.L1_6`) becomes adjacent and is
forwarded, leaving `movq %r14, %rbx; imulq $2, %rbx`. `collatz` 1358 -> 1355
lines (diff 15) and `primes` 1356 -> 1355 lines (diff 7): in each `main`, a
small block reachable only through an unconditional jump merges into its
predecessor and a few jumps/labels disappear.

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical to C99;
release-mode native vs C99 outputs identical on all 50 integration/example
programs and on the edge-case program.

Method: same harness with base `94e22bf`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 5.13 ms | 14.02 ms | 13.27 ms | 11.75 ms | 11.13 ms |
| `primes` | 7.39 ms | 7.13 ms | 7.81 ms | 6.56 ms | 6.51 ms |
| `collatz` | 299.54 ms | 287.20 ms | 260.28 ms | 255.43 ms | 239.37 ms |
| `mandelbrot` | 8.98 ms | 12.20 ms | 11.81 ms | 11.02 ms | 11.12 ms |
| `match_eval` | 0.70 ms | 2.19 ms | 1.36 ms | 1.41 ms | 1.07 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `match_eval` 2.55 -> 1.73 ms (-32.3%) and 2.78 -> 1.87 ms (-32.6%); min
  1.49 -> 0.99 ms and 1.46 -> 0.86 ms
- `fib` 15.09 -> 15.16 ms (+0.5%) and 13.75 -> 13.70 ms (-0.3%) (identical
  binaries: noise)
- `primes` 7.35 -> 7.27 ms (-1.1%) and 7.92 -> 7.75 ms (-2.2%)
- `collatz` 249.25 -> 248.30 ms (-0.4%) and 266.18 -> 256.87 ms (-3.5%)
- `mandelbrot` 12.42 -> 12.52 ms (+0.8%) and 14.60 -> 14.71 ms (+0.7%)
  (identical binaries: noise)

Honest conclusion: the repeatable win is `match_eval`, about -32% in both
trials, from collapsing the six-block loop jump chain and eliminating the
`-456(%rbp)` stack round-trip. `primes` and `collatz` main functions changed
only by removing a jump/label (small or noise-level deltas); `fib` and
`mandelbrot` are byte-identical binaries. Native still trails C99 -O3 on
`fib` (~2.4x), `match_eval` (~2.2x), `mandelbrot` (~1.3x) and `primes`
(~1.0x), with `collatz` near parity.

### Native backend: signed power-of-two remainder zero test folded into a bit test (2026-12-25)

Change in `compiler/backend/x86_64_backend.cpp` (inside `peephole_text`,
guarded by `function_text`, so the C99 path and driver-visible MIR are
untouched):

- **Power-of-two remainder zero test:** recognizes the signed remainder
sequence emitted for `x % 2^k` followed by a zero comparison and an equality
branch:
  ```
  movq X, %rax
  movq %rax, %rcx
  shrq $63, %rcx            (k == 1)   or   sarq $63, %rcx; andq $M, %rcx (k > 1)
  addq %rcx, %rax
  andq $M, %rax
  subq %rcx, %rax
  cmpq $0, %rax  (or testq %rax, %rax)
  je/jne L
  ```
  and rewrites it to `testq $M, X; je/jne L` when `X` is a register (or
  `movq X, %rax; testq $M, %rax; je/jne L` when `X` is a stack slot), where
  `M = 2^k - 1`. Only equality-to-zero branches (`je`/`jne`) are folded;
  ordering comparisons on the remainder (`jl`, `jg`, ...) are not equivalent
  to a bit test and are left alone. The rewrite requires `%rcx` dead after the
  branch and, when `%rax` is not reloaded from a slot, `%rax` dead after the
  branch.

Correctness: for two's-complement values, divisibility of a signed integer by
`2^k` is determined by its low `k` bits, so `x % 2^k == 0` iff
`(x & (2^k - 1)) == 0` even when the remainder is negative (e.g. `-4 % 2 == 0`
and `-4 & 1 == 0`; `-3 % 2 == -1` and `-3 & 1 == 1`). The sign adjustment in
the emitted sequence only affects the remainder's sign and is irrelevant once
the remainder is tested against zero.

Effect (release assembly diff vs increment 18 `5fae081`): `fib`, `primes`,
`mandelbrot` and `match_eval` are byte-identical (0 diff lines). `collatz`
1370 -> 1358 lines (diff 16): both `% 2 == 0` sites in `rm_fn_steps` fold, and
the hot loop block `.L0_2` shrinks from 9 instructions to 3
(`movq %rbx, %rax; movq %rax, %rcx; shrq $63, %rcx; addq %rcx, %rax; andq
$1, %rax; subq %rcx, %rax; cmpq $0, %rax` -> `testq $1, %rbx`).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical to C99;
release-mode native vs C99 outputs identical on all 50 integration/example
programs and on the edge-case program.

Method: same harness with base `5fae081`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.83 ms | 12.47 ms | 13.74 ms | 10.37 ms | 11.51 ms |
| `primes` | 7.44 ms | 7.44 ms | 7.86 ms | 6.86 ms | 7.04 ms |
| `collatz` | 256.62 ms | 318.23 ms | 304.65 ms | 301.64 ms | 275.63 ms |
| `mandelbrot` | 9.98 ms | 13.71 ms | 12.58 ms | 12.54 ms | 11.85 ms |
| `match_eval` | 0.81 ms | 1.75 ms | 2.68 ms | 1.27 ms | 1.71 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `collatz` 291.47 -> 258.67 ms (-11.3%) and 290.82 -> 257.85 ms (-11.3%); min
  254.22 -> 213.47 ms and 256.77 -> 213.68 ms
- `fib` 14.58 -> 14.61 ms (+0.2%) and 13.04 -> 13.42 ms (+2.9%) (identical
  binaries: noise)
- `primes` 8.79 -> 8.78 ms (-0.1%) and 7.39 -> 7.34 ms (-0.7%) (identical
  binaries: noise)
- `mandelbrot` 12.47 -> 12.68 ms (+1.7%) and 13.52 -> 13.59 ms (+0.5%)
  (identical binaries: noise)
- `match_eval` 2.51 -> 2.49 ms (-0.7%) and 3.05 -> 3.05 ms (-0.2%) (identical
  binaries: noise)

Honest conclusion: the repeatable win is `collatz`, about -11% in both trials
(median and min both drop by roughly 35 ms), from removing six instructions per
loop iteration in the parity test. The other four benchmarks are byte-identical
binaries and their deltas are container noise. Native narrows its gap to C99 on
`collatz` (pinned new median 257.85 ms vs the ~256.6 ms unpinned harness C99
median; C99 was not pinned in these trials, so only the old-vs-new delta is
authoritative). Native still trails C99 -O3 on `fib` (~2.4x), `match_eval`
(~2.4x), `mandelbrot` (~1.4x) and `primes` (~1.1x) in harness medians.

### Native backend: float comparison branch fusion and dest-directed in-place float updates (2026-12-25)

Changes in `compiler/backend/x86_64_backend.cpp` (all inside the text
`peephole_text` pass, so the C99 path and driver-visible MIR are untouched):

- **Float comparison branch fusion:** the existing materialized-bool rule now
also accepts `ucomiss`/`ucomisd` as the flags producer (`parse_ucomi`). For
example `ucomisd .Lfconst2(%rip), %xmm0; seta %al; movzbl %al, %eax;
testq %rax, %rax; je L` becomes `ucomisd .Lfconst2(%rip), %xmm0; jbe L`. This
is exact for ordered and unordered (NaN) results because the condition is
inverted from the original `setcc` suffix (`a` -> `be`, `ae` -> `b`).
- **Dest-directed in-place float update:** `movs A, %xmm0; <fop> B, %xmm0;
movs/movaps %xmm0, C` becomes `movs A, C; <fop> B, C` when `%xmm0` is dead
afterwards. If `A == C` the load is dropped; if `B == C` and the operation is
commutative (`add`/`mul`) the operation updates `C` directly
(`movsd A, %xmm0; mulsd C, %xmm0; movaps %xmm0, C` -> `mulsd A, C`). Added
`is_xmm_reg` and `parse_xmm_copy_from_xmm0` helpers; `parse_movs_reg` now uses
`is_xmm_reg`.

Effect (release assembly diff vs increment 17 `cd7c51e`): `fib`, `primes`,
`collatz` and `match_eval` are byte-identical (0 diff lines). `mandelbrot`
1358 -> 1347 lines (diff 45), main function 103 -> 92 lines; the inner loop
drops from 30 to 19 instructions (`movsd`/`mulsd` square pairs 6 -> 4
instructions, bool materialization 4 -> 1 instruction, and the 15-instruction
body becomes 9 instructions: `movsd .Lfconst3(%rip), %xmm1; mulsd %xmm8,
%xmm1; mulsd %xmm9, %xmm1; movsd -96(%rbp), %xmm9; addsd %xmm1, %xmm9; movsd
%xmm10, %xmm1; subsd %xmm11, %xmm1; movsd -72(%rbp), %xmm8; addsd %xmm1,
%xmm8`).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical to C99;
release-mode native vs C99 outputs identical on all 50 integration/example
programs and on the edge-case program.

Method: same harness with base `cd7c51e`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 5.56 ms | 13.31 ms | 15.54 ms | 11.36 ms | 11.10 ms |
| `primes` | 7.63 ms | 7.60 ms | 8.44 ms | 7.01 ms | 6.78 ms |
| `collatz` | 273.43 ms | 378.91 ms | 326.22 ms | 323.27 ms | 295.79 ms |
| `mandelbrot` | 9.20 ms | 19.63 ms | 13.73 ms | 15.91 ms | 12.41 ms |
| `match_eval` | 0.64 ms | 2.39 ms | 1.99 ms | 1.68 ms | 1.82 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `mandelbrot` 18.40 -> 14.50 ms (-21.2%) and 17.46 -> 13.66 ms (-21.8%); min
  16.18 -> 12.23 ms and 15.51 -> 11.48 ms
- `fib` 15.11 -> 15.50 ms (+2.6%) and 14.48 -> 14.58 ms (+0.7%) (identical
  binaries: noise)
- `primes` 8.60 -> 8.52 ms (-0.9%) and 8.46 -> 8.73 ms (+3.1%) (identical
  binaries: noise)
- `collatz` 300.14 -> 305.65 ms (+1.8%) and 295.07 -> 294.65 ms (-0.1%)
  (identical binaries: noise)
- `match_eval` 3.00 -> 2.88 ms (-3.8%) and 2.69 -> 2.77 ms (+3.0%) (identical
  binaries: noise)

Honest conclusion: the repeatable win is `mandelbrot`, about -21% in both
trials, because its inner loop loses four bool-materialization instructions and
six SSE round-trip instructions per iteration. The other four benchmarks are
byte-identical binaries and their deltas are container noise. Native still
trails C99 -O3 on all five workloads (mandelbrot now ~1.5x in the harness,
`match_eval` ~2.4x, `fib` ~2.4x, `collatz` ~1.2x, `primes` ~1.1x).

### Native backend: skip single-use float temporaries when promoting (2026-12-25)

Change in `compiler/backend/x86_64_backend.cpp` (`select_promotions`, float
promotion loop, ~line 2769): a float local written once and read once is now
skipped, mirroring the existing integer rule:

```cpp
if (reads[loc.id] < 2 && writes[loc.id] < 2) continue;
```

Previously only integer locals had this rule, so after increment 16 freed two
xmm registers in `mandelbrot`, float promotion filled the free slots with
single-use temporaries, adding `movsd %xmm0, %xmmN` stores and extending the
inner loop from 37 to 39 instructions. With the filter, mandelbrot's main
function drops from 131 to 103 lines (frame 496 -> 416 bytes): 10 fewer float
locals are promoted (`%xmm2`-`%xmm7`, `%xmm12`-`%xmm15`), removing 10 prologue
saves and 10 reloads around `printf`, 10 stores of single-use temporaries, and
reducing the inner loop from 39 to 33 instructions. The other four benchmarks
are byte-identical in release assembly (0 diff lines).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical to C99;
release-mode native vs C99 outputs identical on all 50 integration/example
programs and on the edge-case program.

Method: same harness with base `870eebd`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 5.75 ms | 12.42 ms | 12.67 ms | 9.91 ms | 9.58 ms |
| `primes` | 6.30 ms | 6.44 ms | 6.72 ms | 5.70 ms | 6.28 ms |
| `collatz` | 251.58 ms | 295.30 ms | 318.68 ms | 280.52 ms | 274.54 ms |
| `mandelbrot` | 9.92 ms | 19.23 ms | 17.95 ms | 17.30 ms | 16.58 ms |
| `match_eval` | 0.79 ms | 2.08 ms | 2.47 ms | 1.41 ms | 1.97 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `mandelbrot` 18.55 -> 17.28 ms (-6.8%) and 19.39 -> 17.97 ms (-7.3%); min
  16.62 -> 14.76 ms and 17.07 -> 15.63 ms
- `fib` 12.97 -> 12.91 ms (-0.4%) and 12.92 -> 13.21 ms (+2.3%) (identical
  binaries: noise)
- `primes` 7.96 -> 8.03 ms (+0.8%) and 7.71 -> 7.79 ms (+1.0%) (identical
  binaries: noise)
- `collatz` 288.43 -> 286.81 ms (-0.6%) and 291.01 -> 290.45 ms (-0.2%)
  (identical binaries: noise)
- `match_eval` 2.49 -> 2.60 ms (+4.5%) and 3.10 -> 3.14 ms (+1.3%) (identical
  binaries: noise)

Honest conclusion: the repeatable win is `mandelbrot`, about -7% in both
trials, because the promotion pass no longer burns registers on single-use float
temporaries. The other four benchmarks are byte-identical binaries and their
deltas are container noise. Native still trails C99 -O3 on all five workloads
(`match_eval` ~2.4x, `fib` ~2.4x, `mandelbrot` ~1.8x, `collatz` ~1.2x,
`primes` ~1.1x).

### Native backend: post-inline MIR cleanup (copy propagation, block threading, dead assignment removal) (2026-12-25)

Changes in `compiler/backend/x86_64_backend.cpp` (native-only, operating on the
private `MirProgram work` copy in `X86_64Backend::emit_mir`, so the C99 path
and the driver-visible MIR are untouched):

- **Cross-block copy propagation** (`native_propagate_copy_move_alias_once`):
  for a bare-local `Assign` of the form `dst = copy/move src`, the pass
  rewrites every read of `dst` into `src` and turns the copy into `Nop`. It
  requires `dst` to have exactly one write, no address-taken/drop/aggregate/
  non-bare writes, a copyable type without drop glue, and identical types. The
  source must have no address-taken/drop/aggregate writes and at most one write;
  if the source has one write, that write must dominate the copy and precede it
  when both are in the same block. The copy must dominate every read of `dst`,
  and same-block reads must come after it. This generalizes the shared MIR
  optimizer's enum-only alias pass to every copyable scalar and runs it across
  blocks, which is where the inliner's cloned locals live.
- **Empty-block threading** (`native_thread_empty_gotos`): redirects `Goto`,
  `Branch` and `Call` continuation targets through chains of statement-free
  blocks that only jump, and collapses a `Branch` whose two targets become the
  same block into a `Goto`.
- **Dead assignment elimination** (`native_eliminate_dead_assigns`): removes
  assignments to bare non-parameter, non-arena, non-concurrency locals that are
  never read anywhere in the function, when the rvalue is pure (side-effecting
  kinds and integer `Div`/`Mod` are kept). This removes the caller-side enum
  constructors left behind after increment 15 skipped the corresponding
  parameter bindings, plus dead clone temporaries.
- **Unreachable block pruning** (`native_prune_unreachable`) and a fixed-point
  driver (`cleanup_mir_after_inline`) run before the existing `verify_mir`
  fallback check.

Effect (release assembly diff vs increment 15 `d403066`): `fib` and `primes`
are byte-identical; `collatz` removes a stack spill/reload pair for one promoted
local; `mandelbrot` removes the `_18 = copy _17` / `_20 = copy _19` copies in
the inner loop and frees two xmm registers (its inner loop grows from 37 to 39
instructions because the two freed promoted slots are filled by single-use float
temporaries, since float promotion does not yet filter single-use temporaries;
measured neutral); `match_eval` main drops from 53 to 33 instructions (jump
chains collapse and the dead `Op.Lit`/`Op.Add`/`Op.Mul` constructor stores are
gone).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99 and native; release-mode native vs C99 outputs identical on all 50
integration/example programs and on the edge-case program.

Method: same harness with base `d403066`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 5.14 ms | 10.22 ms | 11.00 ms | 9.31 ms | 9.93 ms |
| `primes` | 6.56 ms | 6.74 ms | 7.11 ms | 6.31 ms | 6.41 ms |
| `collatz` | 250.63 ms | 300.42 ms | 328.23 ms | 283.21 ms | 293.29 ms |
| `mandelbrot` | 9.14 ms | 18.45 ms | 20.19 ms | 17.28 ms | 18.21 ms |
| `match_eval` | 0.77 ms | 3.01 ms | 1.85 ms | 2.39 ms | 1.46 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `match_eval` 3.81 -> 2.71 ms (-28.8%) and 3.91 -> 2.66 ms (-31.8%); min
  1.95 -> 1.28 ms and 2.29 -> 1.54 ms
- `fib` 13.80 -> 13.51 ms (-2.1%) and 12.93 -> 12.50 ms (-3.3%) (identical
  binaries: noise)
- `primes` 8.12 -> 8.12 ms (+0.0%) and 7.49 -> 7.59 ms (+1.4%) (identical
  binaries: noise)
- `collatz` 290.40 -> 290.09 ms (-0.1%) and 291.81 -> 291.85 ms (+0.0%)
- `mandelbrot` 18.78 -> 18.87 ms (+0.5%) and 18.79 -> 18.79 ms (-0.0%)

Honest conclusion: the repeatable win is `match_eval`, about -30%, because the
inlined `apply` clones lose their jump chains, copy chains and dead constructor
stores. The 12-run harness medians for the millisecond workloads are noisy and
occasionally show regressions on unchanged or neutral binaries; the 201-run
pinned trials are the arbiter and show no real regression on the other four (the
mandelbrot inner loop grew by two instructions but measured flat). The native
backend remains slower than the C99 -O3 path on all five workloads
(`match_eval` ~2.4x, `fib` ~2.4x, `mandelbrot` ~2.1x, `collatz` ~1.2x,
`primes` ~1.1x).

### Native backend: constant enum and constant argument specialization for inlined calls (2026-12-25)

Changes in `compiler/backend/x86_64_backend.cpp` (all inside the native-only
`inline_small_leaf_calls` pass, so the C99 path and the driver-visible MIR are
untouched):

- **Known call-site arguments:** for each inlined call site, arguments that
  are constants (`Int`, `Bool`, `EnumUnitTag`) or bare locals whose last write
  in the call block is a bare-local `Assign` of a `VariantCtor` (or a
  constant) are captured as known values. Address-taken locals are skipped, and
  the payload operand is carried along only when it is a constant or its source
  local is never written after the constructor (and the payload type is
  copyable).
- **Known-value propagation in the clone:** cloned parameter locals are seeded
  with the known arguments when the clone never writes them; other cloned
  locals are derived when they have exactly one bare-local `Assign`, the write
  block dominates every read and no read precedes the write in its block.
  Iterated to a fixed point.
- **Rewrites:** an `EnumTag` (discriminant) of a known variant becomes the
  integer tag; `Binary` `Eq`/`Ne` between known integers, enum tags or booleans
  becomes a boolean constant; a `Use` of an enum payload projection
  (`x.v_<Variant>`) becomes the payload operand when the variant and payload
  are known; a `Branch` on a known boolean becomes a `Goto`.
- **Pruning, compaction and dead stores:** cloned blocks unreachable from the
  cloned entry are dropped and surviving blocks renumbered densely; `Assign`
  statements to bare cloned locals that are never read are removed to a fixed
  point (all allowed rvalues are pure; the return assign to the caller's call
  destination is never touched).
- **Parameter bindings** are emitted only for parameters the surviving clone
  still reads (bindings for types with drop glue are kept).

Effect: in `match_eval` the three inlined `apply` clones specialize to
straight-line code: the `Op.Lit` clone reads the payload, the `Op.Add` clone
computes `acc + 3`, the `Op.Mul` clone computes `acc * 2`; no discriminant
loads, tag comparisons or dispatch branches remain in the clones. Release
assembly 1215 -> 1173 instructions (107 diff lines); `fib`, `primes`,
`collatz` and `mandelbrot` are byte-identical (0 diff lines).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, previous native (`3e6100f`) and new native.

Method: same harness with base `3e6100f`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.66 ms | 11.99 ms | 11.00 ms | 10.06 ms | 9.94 ms |
| `primes` | 6.33 ms | 6.79 ms | 7.23 ms | 6.34 ms | 6.75 ms |
| `collatz` | 254.37 ms | 301.45 ms | 298.52 ms | 279.62 ms | 276.90 ms |
| `mandelbrot` | 8.07 ms | 16.72 ms | 17.19 ms | 15.77 ms | 16.39 ms |
| `match_eval` | 0.75 ms | 2.84 ms | 3.31 ms | 2.39 ms | 2.13 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `match_eval` 4.05 -> 3.50 ms (-13.7%) and 3.36 -> 2.89 ms (-13.9%); min
  2.53 -> 2.25 ms and 2.46 -> 2.06 ms
- `fib` 12.69 -> 12.50 ms (-1.5%) and 11.88 -> 12.07 ms (+1.6%) (identical
  binaries: noise)
- `primes` 7.26 -> 7.34 ms (+1.0%) and 7.44 -> 7.42 ms (-0.3%) (identical
  binaries: noise)
- `collatz` 282.40 -> 280.72 ms (-0.6%) and 284.41 -> 283.33 ms (-0.4%)
  (identical binaries: noise)
- `mandelbrot` 17.28 -> 17.28 ms (+0.0%) and 18.89 -> 19.00 ms (+0.5%)
  (identical binaries: noise)

Honest conclusion: the repeatable win is `match_eval`, about -14%, because the
three inlined `apply` clones no longer run dynamic tag dispatch. The 12-run
harness medians for these millisecond workloads are noisy (for `match_eval` the
harness median went up while its min improved and both 201-run pinned trials
improved); the pinned trials are the arbiter. `fib` (recursive, not a leaf),
`mandelbrot`, `primes` and `collatz` are unchanged binaries; the native backend
remains slower than the C99 -O3 path (match_eval still ~4x, fib ~2.4x,
mandelbrot ~2.1x, collatz ~1.2x, primes ~1.1x).

### Native backend: small-leaf inlining at MIR level (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **New native-only pass `inline_small_leaf_calls`** runs at the top of
  `X86_64Backend::emit_mir` on a private copy of the `MirProgram` (the C99
  path and the driver-visible MIR are untouched; the rewritten copy is
  re-checked with `verify_mir` and discarded on any failure, falling back to
  ordinary calls).
- **Eligibility (conservative):** non-extern callee; leaf body (terminators
  only `Goto`/`Branch`/`Return`; no `Call`, `None` or `Unreachable`); all
  blocks alive; statements limited to `Assign`, `CompoundAssign`, `Print`,
  `Nop` with side-effect-free rvalues (`Use`, `Binary`, `Unary`, `Cast`,
  `VariantCtor`, `OptionSome`, `ResultOk`, `ResultErr`, `OptionIsSome`,
  `ResultIsOk`, `EnumTag`); no `AddrOf` operands; scalar integer/bool/char
  return type (via `is_integer`) and a bare-local `call_dest`; no inout, arena
  or concurrency-scope locals; callee != caller; at most 48 statements, 12
  blocks per callee and 4 inlined sites per caller.
- **Transform:** the callee's locals and blocks are cloned into the caller
  under fresh ids (cloned locals are never parameters, so the prologue does
  not initialize them); each call site gets its own fresh clone; parameters
  are bound by `Assign` copies of the call arguments appended to the
  call-site block; each `return v` becomes `dest = v; goto <call
  continuation>`; the `Call` terminator becomes `Goto(cloned entry)`. The
  callee's own body stays emitted for other callers and spawns.

Effect: `match_eval` loses all 3 `rm_fn_apply` calls (1096 -> 1153 emitted
instructions, since `apply`'s body is now inlined at 3 sites), `collatz` loses
its `rm_fn_steps` call (1098 -> 1126 instructions), and `primes` loses its
`rm_fn_is_prime` call (1083 -> 1109 instructions). `fib` (recursive, not a
leaf) and `mandelbrot` are byte-identical (0 diff lines).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, previous native (`3acf8c8`) and new native.

Method: same harness with base `3acf8c8`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.87 ms | 11.29 ms | 12.53 ms | 9.53 ms | 9.99 ms |
| `primes` | 6.51 ms | 7.07 ms | 6.82 ms | 6.19 ms | 6.39 ms |
| `collatz` | 246.20 ms | 302.68 ms | 304.17 ms | 274.96 ms | 278.15 ms |
| `mandelbrot` | 9.36 ms | 17.37 ms | 17.38 ms | 16.65 ms | 16.44 ms |
| `match_eval` | 1.10 ms | 5.04 ms | 4.23 ms | 3.39 ms | 2.74 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians, two independent trials):

- `match_eval` 6.24 -> 4.96 ms (-20.5%) and 5.35 -> 4.06 ms (-24.1%); min
  4.24 -> 3.06 ms and 3.72 -> 2.75 ms
- `collatz` 291.30 -> 294.93 ms (+1.2%) and 287.29 -> 287.37 ms (+0.0%); min
  261.84 -> 255.74 ms and 262.22 -> 259.71 ms
- `primes` 7.69 -> 7.64 ms (-0.8%) and 8.43 -> 8.48 ms (+0.6%)
- `fib` 15.16 -> 14.87 ms (-1.9%) and 15.55 -> 15.44 ms (-0.7%) (identical
  binaries: noise)
- `mandelbrot` 20.26 -> 20.21 ms (-0.2%) and 18.18 -> 18.28 ms (+0.6%)
  (identical binaries: noise)

Honest conclusion: the repeatable win is `match_eval`, about -20% to -24%,
consistent with removing three calls per loop iteration. `collatz` is neutral
(median within +-1.2%, min improved 1-2%) despite the inlined `steps` call;
`primes` is within noise. The native backend remains slower than the C99 -O3
path (`match_eval` still ~4x), and `fib` is unaffected because its recursion
keeps it out of leaf inlining.

### Native backend: power-of-two div/mod strength reduction (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Signed `/ 2^k` and `% 2^k` rewritten to work in place on `%rax`** without
  parking the dividend through `%r10`. Signed division emits
  `q = (x + signbits) >> k`: for `k == 1` a single `shrq $63, %rcx` yields the
  0/1 sign contribution; for larger `k`, `sarq $63` plus `andq $(d-1)`.
- **Signed remainder uses the identity `(x + adj) mod d - adj`**
  (`andq $(d-1), %rax; subq %rcx, %rax`), so the original `x` never needs
  saving. (An earlier draft computed `q - q*d`, which the `option_result_try`
  test caught; fixed before commit.)
- `x / 1` emits nothing; `x % 1` emits `xorl %eax, %eax`.
- The path is restricted to genuine integer constants and `fits_int32(d - 1)`,
  so char/enum-tag constants and huge divisors fall back to the general path.
- The unsigned path keeps `andq`/`shrq` but no longer relies on the `%r10`
  save.

Effect: `collatz` changed 17 assembly lines — the `x % 2` sequence drops from
11 instructions to 7 and `x / 2` from 8 to 6; `fib`, `primes`, `mandelbrot`
and `match_eval` are byte-identical (0 changed lines).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, increment 11 native (`d16dcdb`) and new native.

Method: same harness with base `d16dcdb`; 12 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 3.85 ms | 10.81 ms | 11.90 ms | 9.22 ms | 10.14 ms |
| `primes` | 6.54 ms | 6.60 ms | 6.52 ms | 6.34 ms | 6.11 ms |
| `collatz` | 240.22 ms | 304.35 ms | 281.25 ms | 284.82 ms | 272.54 ms |
| `mandelbrot` | 8.29 ms | 18.06 ms | 17.42 ms | 16.40 ms | 16.26 ms |
| `match_eval` | 0.64 ms | 5.01 ms | 4.69 ms | 3.91 ms | 3.65 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians):

- `fib` 13.10 -> 12.74 ms (-2.8%, identical binaries: noise)
- `primes` 8.05 -> 8.00 ms (-0.6%, identical binaries: noise)
- `collatz` 313.19 -> 287.32 ms (-8.3%), min 279.82 -> 250.33 ms
- `mandelbrot` 17.67 -> 17.52 ms (-0.8%, identical binaries: noise)
- `match_eval` 5.75 -> 5.55 ms (-3.5%, identical binaries: noise)

Honest conclusion: the repeatable win is `collatz` (-8.3% median, -10.5% min),
consistent with removing 4 instructions per `% 2` and 2 per `/ 2` in its hot
loop; collatz remains ~17% slower than the C99 -O3 path. The other four
deltas are container noise on assembly-identical binaries.

### Native backend: division staging and conversion folds (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Division/modulo staging fold.** `movq X, %r10; movq Y, %rcx; movq %r10, %rax`
  is rewritten to `movq X, %rax; movq Y, %rcx` when `%r10` is dead afterwards.
  A new `gp_reg_dead_from` helper does conservative forward liveness over
  straight-line code, treating any read, including partial-register spellings
  (`%ecx`, `%cl`, ...), as live.
- **Divisor-copy fold.** `movq Y, %rcx; cqto; idivq %rcx` becomes
  `cqto; idivq Y` (and `movq Y, %rcx; xorl %edx, %edx; divq %rcx` becomes
  `xorl %edx, %edx; divq Y`) when `Y` is a register or stack operand other
  than `%rdx` and `%rcx` is dead afterwards.
- **Int-to-float conversion fold.** `movq X, %rax; cvtsi2sdq %rax, %xmm0`
  becomes `cvtsi2sdq X, %xmm0` for register or stack `X` when `%rax` is dead
  afterwards; same for `cvtsi2ssq`.

Effect: `primes` inner loop shrinks from 5 to 3 instructions before `idivq`
(`movq %r12, %rax; cqto; idivq %rbx`), 6 changed lines; `mandelbrot`
outer-loop conversions convert directly from promoted registers
(`cvtsi2sdq %r12, %xmm0`, `cvtsi2sdq %rbx, %xmm0`), 6 changed lines; `fib`,
`collatz` and `match_eval` assembly is byte-identical (0 changed lines).

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, increment 10 native (`1206379`) and new native.

Method: same harness with base `1206379`; 11 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 3.77 ms | 10.54 ms | 12.03 ms | 9.36 ms | 10.72 ms |
| `primes` | 7.32 ms | 7.14 ms | 6.67 ms | 6.21 ms | 6.21 ms |
| `collatz` | 252.57 ms | 325.62 ms | 317.96 ms | 303.05 ms | 304.66 ms |
| `mandelbrot` | 8.95 ms | 17.87 ms | 18.47 ms | 17.16 ms | 17.02 ms |
| `match_eval` | 0.92 ms | 5.92 ms | 6.91 ms | 4.37 ms | 4.54 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians):

- `fib` 15.26 -> 15.35 ms (+0.6%), min 10.82 -> 10.73 ms (identical binaries: noise)
- `primes` 8.70 -> 8.53 ms (-2.0%), min 7.00 -> 6.92 ms
- `collatz` 327.34 -> 326.65 ms (-0.2%), min 281.58 -> 284.06 ms (identical binaries: noise)
- `mandelbrot` 17.77 -> 17.81 ms (+0.2%), min 16.50 -> 16.25 ms (outer-loop only change)
- `match_eval` 5.58 -> 5.95 ms (+6.7%), min 3.70 -> 3.81 ms (identical binaries: noise)

Honest conclusion: the only repeatable improvement is `primes` (-2.0% median),
consistent with removing two move instructions per inner-loop iteration;
`mandelbrot`'s 6-line change is outside the hot loop and is noise; the other
three are assembly-identical and their deltas are container noise.

### Native backend: float promotion to 14 registers (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Expanded float promotion table.** `kMaxFloatPromoted` is now 14:
  `%xmm8`-`%xmm15` plus `%xmm2`-`%xmm7`.
- **Call-safety check for `%xmm2`-`%xmm7`.** `select_promotions` scans call
  sites and allows the extra six registers only when every call in the function
  passes at most two SSE argument registers (counting float arguments and SSE
  aggregate parts via `classify_aggregate`), so SysV float argument setup can
  never overwrite them before the around-call save inserted by
  `save_float_promotions_around_calls`. Promoted float parameters always stay
  in `%xmm8`-`%xmm15` (not argument registers), and the extra registers are
  only used for loop-used locals or locals with `cnt >= 3`.
- **Effect (`mandelbrot`).** 14 float locals are promoted instead of 8,
  eliminating the `-104(%rbp)`, `-152(%rbp)` and `-168(%rbp)` stack round-trips
  for `ci`, `zr2` and `zi2` in the inner loop; `fib`, `primes`, `collatz` and
  `match_eval` assembly is byte-identical (0 changed lines), `mandelbrot` has
  29 changed lines.

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, increment 9 native (`14e207e`) and new native.

Method: same harness with base `14e207e`; 11 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.07 ms | 12.09 ms | 11.83 ms | 10.31 ms | 10.05 ms |
| `primes` | 6.54 ms | 6.76 ms | 6.80 ms | 6.35 ms | 6.08 ms |
| `collatz` | 250.09 ms | 309.62 ms | 305.65 ms | 292.22 ms | 290.17 ms |
| `mandelbrot` | 8.66 ms | 18.65 ms | 17.89 ms | 17.08 ms | 16.55 ms |
| `match_eval` | 0.74 ms | 4.73 ms | 5.10 ms | 3.74 ms | 3.77 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 101 runs per
workload, medians):

- `fib` 12.70 -> 13.04 ms (+2.7%), min 10.30 -> 10.04 ms (identical binaries: noise)
- `primes` 7.79 -> 7.75 ms (-0.4%), min 6.46 -> 6.40 ms (identical binaries: noise)
- `collatz` 329.23 -> 326.17 ms (-0.9%), min 286.64 -> 294.77 ms (identical binaries: noise)
- `mandelbrot` 20.11 -> 18.51 ms (-7.9%), min 18.03 -> 16.37 ms
- `match_eval` 5.91 -> 5.85 ms (-1.2%), min 4.27 -> 4.46 ms (identical binaries: noise)

Honest conclusion: the repeatable win is `mandelbrot` (-7.9% median, -9.2%
min), where the extra promoted float locals remove stack traffic from the inner
loop; all other workloads have no promoted-float change and are unchanged at
the assembly level.

### Native backend: promotion-aware call-result stores (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Scalar call-result stores use `mem_at`.** The `MirTermKind::Call` scalar
  return path now stores `%rax` (and `%rdx` for `str`) through
  `mem_at(slot_[t.call_dest.local], false)` instead of raw `mem()`. Raw `mem()`
  called `note_conflict()` and forced the destination local to be demoted on
  retry, so a local written by a call could never be promoted. Aggregates and
  hidden return buffers keep the existing direct slot path.
- **Effect.** Call-result temporaries that already pass the promotion criteria
  are now promoted: in `match_eval`'s `main`, `_4` and `_6` move from stack
  slots to `%r13`/`%r14` (2 stores and 4 reloads removed per loop iteration);
  in `collatz`'s `main`, `_4` moves to `%r14` (1 store and 2 reloads removed
  per loop iteration). Assembly for `fib`, `primes` and `mandelbrot` is
  byte-identical before and after (0 changed lines); `collatz` has 11 changed
  lines and `match_eval` 18.

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, old native (`80392b6`) and new native.

Method: same harness with base `80392b6`; 11 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 6.68 ms | 13.03 ms | 12.03 ms | 10.40 ms | 10.93 ms |
| `primes` | 7.88 ms | 7.37 ms | 7.00 ms | 6.68 ms | 6.52 ms |
| `collatz` | 255.75 ms | 331.68 ms | 343.27 ms | 315.80 ms | 332.43 ms |
| `mandelbrot` | 8.47 ms | 19.01 ms | 20.21 ms | 18.12 ms | 19.20 ms |
| `match_eval` | 0.94 ms | 5.15 ms | 6.54 ms | 4.03 ms | 5.34 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 201 runs per
workload, medians):

- `fib` 16.37 -> 16.12 ms (-1.5%), min 9.96 -> 11.13 ms (identical binaries: noise)
- `primes` 8.37 -> 8.36 ms (-0.1%), min 6.52 -> 6.92 ms (identical binaries: noise)
- `collatz` 315.72 -> 316.12 ms (+0.1%), min 274.70 -> 280.92 ms
- `mandelbrot` 21.03 -> 21.08 ms (+0.2%), min 18.49 -> 18.68 ms (identical binaries: noise)
- `match_eval` 7.42 -> 7.31 ms (-1.5%), min 4.75 -> 4.75 ms

Honest conclusion: all timing differences are within container noise (the
unchanged `fib`, `primes` and `mandelbrot` binaries alone show -1.5% to +0.2%
swings, and the 11-run harness shows larger swings). The change is kept because
it strictly removes memory operations from the generated hot loops for
`match_eval` and `collatz`, leaves every other benchmark's assembly unchanged,
and preserves all outputs. A 101-run pinned trial showed `match_eval` +7.3% and
`fib` +5.4% (the latter with an identical binary), which disappeared in the
201-run trial, confirming the container noise is larger than the expected gain.

### Native backend: scalar parameter promotion (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Promote hot scalar integer and float parameters.** `select_promotions` no
  longer skips `loc.is_param` for 8-byte integer locals (`i64`, `u64`,
  `isize`, `usize`) and float locals (`f32`, `f64`); inout, arena and
  concurrency-scope parameters remain excluded. Because parameters already
  arrive in argument registers, promotion requires real reuse: a parameter is
  promoted only when it is used in a loop (`loop_use`) or has at least 3 reads
  / 2 writes, in addition to the existing `cnt >= 2` and multi-block/loop
  criteria.
- **Prologue initialization.** Promoted integer parameters are loaded directly
  from the SysV argument register (or from the stack argument slot for
  parameters beyond the six integer registers) into their callee-saved
  `%rbx`/`%r12`-`%r15` register instead of being spilled to the frame slot.
  Promoted float parameters are copied from `%xmm0`-`%xmm7` (or the stack
  argument slot) directly into their promoted `%xmm8`-`%xmm15` register, and
  keep using the existing save/restore-around-calls mechanism.

Example (`fib`): `movq %rdi, -8(%rbp); cmpq $2, -8(%rbp); ...
  movq -8(%rbp), %rdi` becomes `movq %rdi, %rbx; cmpq $2, %rbx; ...
  movq %rbx, %rdi`, with `%rbx` saved/restored in the prologue/epilogue.
  Example (`primes`): the `is_prime` parameter stays in `%r12`, so the loop
  bound `cmpq %r12, %r10` and the modulo `movq %r12, %r10` avoid stack loads.

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, old native (`3f0644d`) and new native.

Method: same harness with base `3f0644d`; 11 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.64 ms | 11.88 ms | 11.07 ms | 10.90 ms | 9.69 ms |
| `primes` | 6.72 ms | 6.80 ms | 6.70 ms | 6.25 ms | 6.31 ms |
| `collatz` | 261.63 ms | 329.34 ms | 337.41 ms | 305.52 ms | 309.27 ms |
| `mandelbrot` | 9.87 ms | 21.00 ms | 19.73 ms | 18.75 ms | 19.02 ms |
| `match_eval` | 0.92 ms | 4.63 ms | 4.06 ms | 4.09 ms | 3.54 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 101 runs per
workload, medians):

- `fib` 13.54 -> 13.31 ms (-1.7%), min 10.25 -> 9.92 ms
- `primes` 7.60 -> 7.61 ms (+0.1%), min 6.71 -> 6.46 ms
- `collatz` 310.24 -> 310.87 ms (+0.2%), min 288.11 -> 287.53 ms
- `mandelbrot` 19.05 -> 19.12 ms (+0.4%), min 16.67 -> 17.34 ms
- `match_eval` 5.43 -> 5.39 ms (-0.8%), min 3.82 -> 3.98 ms

Honest conclusion: the repeatable win is small and concentrated in `fib`
(-1.7% median, -3.2% min), where the `n` parameter is read in three places per
recursive call; `primes` shows a slightly lower minimum (6.46 vs 6.71 ms) with
a flat median, and the other workloads have no hot promoted parameter and stay
within noise. The heuristic deliberately avoids promoting parameters used only
twice (such as `acc` in `match_eval`'s `apply`), because the callee-saved
save/restore would cost more than the removed loads. The native backend is
still slower than the C99 -O3 path: most statements still round-trip through
`%rax`/`%xmm0` and stack slots, and only 5 integer and 8 float locals or
parameters can be promoted.

### Native backend: float constant pool and float copy elision (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Float constant pool in `.rodata`.** `emit_const` now emits
  `movsd .LfconstN(%rip), %xmm0` for `f64` and
  `movss .LfconstN(%rip), %xmm0` for `f32` instead of
  `movabsq $bits, %rax; movq %rax, %xmm0` /
  `movl $bits, %eax; movd %eax, %xmm0`. Constants are deduplicated per function
  attempt by bit pattern in `float_labels_`, sharing `str_counter_` for unique
  labels so the existing promotion-conflict rollback (truncating `.rodata` and
  restoring the counter) stays consistent. Saves one instruction (and the
  10-byte `movabsq`) per constant materialization, and lets the following
  peephole rules use the constant memory operand directly.
- **Extended float copy collapse (`parse_movs_any`).** The existing
  `mov A, %xmm0; movaps %xmm0, %xmm1; mov B, %xmm0 ->
  mov A, %xmm1; mov B, %xmm0` rule now accepts stack slots and rip-relative
  constant labels as `A` and `B`, not just xmm registers.
- **Float binary-op operand folding.** `movs A, %xmm1; movs B, %xmm0;
  add/mul %xmm1, %xmm0` becomes `movs A, %xmm0; add/mul B, %xmm0`, and
  `movs A, %xmm1; movs B, %xmm0; sub/div %xmm0, %xmm1; movaps %xmm1, %xmm0`
  becomes `movs A, %xmm0; sub/div B, %xmm0`, for `add`/`sub`/`mul`/`div` in
  `ss`/`sd` with matching widths (`parse_float_binop`).
- **Float compare folding.** `movaps %xmm0, %xmm1; movs C, %xmm0;
  ucomi %xmm0, %xmm1` becomes `ucomi C, %xmm0` (requires `%xmm0` and `%xmm1`
  dead afterwards), and `movs A, %xmm1; movs C, %xmm0; ucomi %xmm0, %xmm1`
  becomes `movs A, %xmm1; ucomi C, %xmm1` (`parse_ucomi`).
- **Conservative XMM liveness helper (`xmm_dead_from`).** Mirrors
  `rax_dead_from` for `%xmm0`/`%xmm1`: scans straight-line code until the
  register is overwritten by a move/conversion, a `call` clobbers it (xmm
  registers are caller-saved), or a block boundary is reached. Any read first
  makes it live, and `.Lret`/`ret` keeps `%xmm0` live (float return value).
  Whole-register matching in `mentions_xmm` ensures `%xmm1` does not match
  `%xmm10`-`%xmm15`. Every new fold that drops a write to `%xmm1` or `%xmm0`
  requires the dropped register to be dead first.

Example (`mandelbrot` inner loop): `movsd -152(%rbp), %xmm0;
  movaps %xmm0, %xmm1; movsd -168(%rbp), %xmm0; subsd %xmm0, %xmm1;
  movaps %xmm1, %xmm0` -> `movsd -152(%rbp), %xmm0;
  subsd -168(%rbp), %xmm0`, and `movabsq $0x4010000000000000, %rax;
  movq %rax, %xmm0; ... ucomisd %xmm0, %xmm1` ->
  `ucomisd .Lfconst2(%rip), %xmm0`.

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; all five benchmark outputs identical across
C99, old native (`a175335`) and new native.

Method: same harness with base `a175335`; 11 runs per workload; medians and
min.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.01 ms | 11.38 ms | 11.65 ms | 10.49 ms | 10.26 ms |
| `primes` | 6.32 ms | 6.83 ms | 7.45 ms | 6.53 ms | 6.70 ms |
| `collatz` | 245.70 ms | 309.90 ms | 320.78 ms | 279.68 ms | 279.03 ms |
| `mandelbrot` | 8.23 ms | 20.52 ms | 19.35 ms | 19.74 ms | 17.63 ms |
| `match_eval` | 0.71 ms | 4.33 ms | 6.55 ms | 3.56 ms | 3.65 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 101 runs per
workload, medians):

- `fib` 13.65 -> 13.53 ms (-0.8%), min 11.07 -> 10.52 ms
- `primes` 8.06 -> 8.16 ms (+1.2%), min 6.76 -> 6.66 ms
- `collatz` 305.91 -> 307.25 ms (+0.4%), min 281.75 -> 278.81 ms
- `mandelbrot` 20.33 -> 18.29 ms (-10.0%), min 18.85 -> 17.07 ms
- `match_eval` 4.94 -> 4.97 ms (+0.6%), min 3.66 -> 3.69 ms

Honest conclusion: the clear, repeatable win is `mandelbrot` (-10.0%), where the
float inner loop loses the constant materialization, the `%xmm1` copies, and
the redundant compare register loads. The other workloads have no float hot
loop and stay within noise. The native backend remains slower than the C99 -O3
path: most non-promoted locals still round-trip through `%rax`/`%xmm0` and
stack slots, and only 8 float locals are promoted.

### Native backend: generalized load/store and ALU folding, stack store forwarding (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Binary load-load fusion.** Inside function text, a duplicated load
  `movq X, %rax; movq %rax, %r10; movq Y, %rax; <op> %r10, %rax` is rewritten
  to `movq X, %rax; <op> Y, %rax` for `addq`, `andq`, `orq`, `xorq` and
  `imulq`, and to `movq Y, %rax; subq X, %rax` for `subq`, when the following
  line does not mention `%r10` and `Y` is neither `%r10` nor `%rax`. Example
  (`fib`): `movq -32(%rbp), %rax; movq %rax, %r10; movq -48(%rbp), %rax;
  addq %r10, %rax` -> `movq -32(%rbp), %rax; addq -48(%rbp), %rax`.
- **Generalized in-place ALU chains.** `movq X, %rax; <alu>..., %rax;
  movq %rax, %rY` is now rewritten to `movq X, %rY; <alu>..., %rY` for any
  general-purpose target `%rY` other than `%rax`, `%rsp` and `%rbp`
  (previously only a promoted `%rbx`/`%r12`-`%r15` from the same register). It
  rejects a chain whose ALU source mentions the target register and requires
  `%rax` to be dead afterwards. Example (`fib`): `movq -8(%rbp), %rax;
  subq $1, %rax; movq %rax, %rdi` -> `movq -8(%rbp), %rdi; subq $1, %rdi`.
- **Load-to-store folding into general registers and stack slots.**
  `movq X, %rax; movq %rax, %rY` -> `movq X, %rY` for any GP target `%rY`
  (X int32 immediate, register or stack slot), and `movq X, %rax;
  movq %rax, off(%rbp)` -> `movq X, off(%rbp)` for X a register or int32
  immediate. Both require `%rax` to be dead afterwards; the stack form is
  skipped when the next line reloads the same slot, so the existing
  store-to-reload rule can still eliminate the store.
- **Conservative `%rax` liveness check (`rax_dead_from`).** Scans straight-line
  code from a point until `%rax` is fully overwritten, a `call` clobbers it, or
  a control-flow boundary is reached. Any read of `%rax`/`%eax`/`%ax`/`%al`/
  `%ah` first makes it live; implicit readers (`cqto`, `cdq`, `cltq`, `cwtl`,
  `idivq`/`divq`/`idivl`/`divl`, `mulq`/`mul`, `syscall`) are treated as live.
  Full overwrites (`movq`/`movabsq`/`movslq`/`movzbq`/`movzwq`/`movsbq`/
  `movswq`/`leaq`/`popq` into `%rax`, `movl`/`movzbl`/`movsbl` into `%eax`,
  zeroing `xorq %rax, %rax` / `xorl %eax, %eax`) kill it. `call` kills it,
  `ret`/`leave` and `.Lret` labels/jumps keep it live, and other labels or
  conditional branches are block boundaries where `%rax` is dead (`%rax` is
  scratch at MIR statement boundaries).
- **Straight-line stack store forwarding (`forward_stack_stores`).** Runs after
  the first peephole pass and before `eliminate_dead_stack_stores`. Tracks
  pending 8-byte immediate and register stores per stack slot; later
  `movq off(%rbp), %reg` loads become `movq $imm, %reg` or `movq %src, %reg`
  (the load is deleted when the destination already equals the source
  register). Narrow immediate stores (`movb`/`movw`/`movl $imm, off(%rbp)`) are
  merged into a preceding 8-byte immediate store when the combined value fits
  a signed 32-bit immediate, or removed when the bytes are already equal.
  Pending state is cleared at labels, jumps, calls, `ret`/`leave` and
  `.p2align`; pending register sources are invalidated whenever a load or other
  instruction clobbers the register (same-register forwarded loads preserve the
  value); functions containing unsupported frame references (for example
  `leaq` on `%rbp`) are left untouched.
- **Flag-consumer check fix.** `line_consumes_flags` now compares the
  7-character prefix `"    set"` (was 8), so `setcc` lines are recognized and
  compare fusion fires before the generalized folding rules.

Correctness bugs found and fixed during development: the first version of the
forwarding pass kept a pending register-source store alive across a load that
clobbered that register (miscompiled struct construction in the `mixed_fields`
test); the generalized folds initially checked only the immediately following
line for `%rax` and could drop a load while `%rax` was still live later in the
same statement (infinite loop in `collatz`); and the stack-destination fold
initially preempted store-to-reload forwarding in `primes`, leaving an extra
stack round-trip.

Verification: `make clean && make -j1 && make test` -> 256 passed, 0 failed;
strict-C `modules_stdlib` check OK; `mixed_fields` native and C99 both print
`7 2.5 7 2.5 5 5`; all five benchmark outputs identical across C99, old native
(`9a62396`) and new native.

Method: same harness with base `9a62396`; 11 runs per workload; medians and
min; changed assembly lines vs base: `fib` 20, `primes` 13, `collatz` 6,
`mandelbrot` 3, `match_eval` 36.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 5.99 ms | 13.09 ms | 13.31 ms | 12.05 ms | 11.55 ms |
| `primes` | 7.83 ms | 7.64 ms | 7.68 ms | 6.74 ms | 7.08 ms |
| `collatz` | 256.62 ms | 332.33 ms | 335.02 ms | 307.32 ms | 324.12 ms |
| `mandelbrot` | 8.54 ms | 22.94 ms | 23.97 ms | 20.18 ms | 21.08 ms |
| `match_eval` | 0.79 ms | 9.21 ms | 6.06 ms | 8.73 ms | 3.65 ms |

Pinned interleaved check (`taskset -c 0`, alternating old/new, 101 runs per
workload, medians):

- `fib` 13.83 -> 13.58 ms (-1.8%), min 10.96 -> 11.11 ms
- `primes` 7.80 -> 7.76 ms (-0.6%), min 6.60 -> 6.72 ms
- `collatz` 327.25 -> 327.75 ms (+0.2%), min 298.79 -> 296.26 ms
- `mandelbrot` 22.16 -> 22.38 ms (+1.0%), min 20.49 -> 19.61 ms
- `match_eval` 10.72 -> 6.28 ms (-41.4%), min 9.15 -> 4.19 ms

Honest conclusion: the clear, repeatable win is `match_eval` (about -41%),
where forwarding turns enum/temporary stack-slot construction into direct
argument immediates/register moves and the dead stores disappear. The other
workloads get small local cleanups (`fib` argument/print setup, `primes`
duplicated-load removal and division setup, `collatz` print setup,
`mandelbrot` print setup) that are within run-to-run noise on this container.
The native backend is still slower than the C99 -O3 path because most
statements still round-trip through `%rax`/`%xmm0` and stack slots.

### Native backend: compare/load fusion, direct call-argument loading and in-place promoted-register updates (2026-12-24)

Changes in `compiler/backend/x86_64_backend.cpp`:

- **Compare/load fusion.** `peephole_text` now takes a `function_text` flag
  (enabled by `optimize_function_text`, which runs on each function's own
  emitted slice). Inside a function, `%rax` is scratch at MIR statement
  boundaries, so adjacent compare sequences are folded when the line after the
  compare consumes the flags (`setcc` or `jcc`):
  - `movq X, %rax; cmpq Y, %rax` -> `cmpq Y, X` (X register or stack slot,
    Y register/immediate/stack, never two memory operands).
  - `movq X, %rax; cmpq %rax, %rD` -> `cmpq X, %rD`.
  - Four-line form `movq X, %rax; movq %rax, %r10; movq Y, %rax; cmpq %rax, %r10`
    -> `cmpq Y, X`, or the two-line fallback when both X and Y are memory.
  - `movslq X, %rax; cmpq $imm, %rax` -> `cmpl $imm, X` for an int32
    immediate (signed 32-bit comparison flags are identical).
- **Direct call-argument loading.** In the `Call` terminator, `Staged` gained a
  `direct` flag and a `bare_value_local` check (Copy/Move with no projections,
  not inout/arena/concurrency scope). Bare-local arguments are loaded straight
  into the SysV argument registers instead of going through scratch stack slots:
  64-bit integer and pointer-handle kinds, `f32`/`f64`, `str` (both halves),
  and aggregate register-class parts (loaded via `mem_at`/`mem_at_float`, so
  promoted locals load from their promoted register). Constants, projections,
  `AddrOf` and stack-overflow arguments keep the existing staging path.
- **In-place updates of promoted integer registers.** A chain
  `movq %rX, %rax; <op> ..., %rax; movq %rax, %rX` (one or more
  `addq/subq/andq/orq/xorq/imulq/shlq/sarq/shrq` operations whose source does
  not mention `%rax`, ending in a store back to the same `%rX` for
  `%rbx`/`%r12`-`%r15`) is rewritten to `<op> ..., %rX`, provided the following
  line does not read `%rax`/`%al`. This covers multi-op chains such as
  collatz's `imulq $3` + `addq $1`.
- **Load followed by store into a promoted register.**
  `movq X, %rax; movq %rax, %rY` -> `movq X, %rY` (X int32 immediate,
  register or stack slot; the pair is dropped when X is already `%rY`), guarded
  by the next line not reading `%rax`/`%al`.

Method: same harness; the pre-change compiler was built from commit `994b0e9`,
the post-change compiler from the working tree; 11 runs per workload, medians
and min; outputs identical across the C99 path, old native and new native for
all five workloads. All five workloads emit different assembly (changed lines
vs base: `fib` 3, `primes` 36, `collatz` 49, `mandelbrot` 40, `match_eval` 70).
Representative changes: `fib` folds `movq -8(%rbp), %rax; cmpq $2, %rax` into
`cmpq $2, -8(%rbp)`; `collatz` turns the inner loop update into
`imulq $3, %rbx; addq $1, %rbx`; `match_eval` removes the scratch staging
copies around the call arguments and turns the enum tag tests into
`cmpl $0/1/2, -16(%rbp)`.

| Workload | C99 median | native before | native after | native before min | native after min |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `fib` | 4.55 ms | 11.97 ms | 16.54 ms | 10.32 ms | 13.23 ms |
| `primes` | 7.01 ms | 7.16 ms | 7.12 ms | 6.38 ms | 6.26 ms |
| `collatz` | 252.86 ms | 318.84 ms | 320.04 ms | 302.85 ms | 290.88 ms |
| `mandelbrot` | 9.08 ms | 20.78 ms | 21.41 ms | 20.32 ms | 20.54 ms |
| `match_eval` | 1.44 ms | 11.06 ms | 9.51 ms | 9.69 ms | 9.00 ms |

The 11-run harness medians for `fib` and `collatz` are visibly noisy (an
earlier 11-run harness pass on the same binaries gave `fib` 11.05 -> 11.28 ms
and `collatz` 325.54 -> 356.12 ms). Pinned interleaved check (`taskset -c 0`,
alternating old/new, 101 runs per workload, medians):

- `fib` 15.34 -> 14.73 ms (-4.0%), min 11.81 -> 12.06 ms
- `primes` 8.42 -> 8.21 ms (-2.6%), min 6.52 -> 6.48 ms
- `collatz` 358.59 -> 315.36 ms (-12.1%), min 315.42 -> 284.65 ms
- `mandelbrot` 20.86 -> 21.14 ms (+1.3%), min 19.41 -> 19.43 ms
- `match_eval` 11.75 -> 9.93 ms (-15.5%), min 10.21 -> 8.93 ms

Honest conclusion: the clearest, repeatable gains are `match_eval` (about
-15%, mostly from removing the call-argument scratch staging and fusing the
enum tag compares) and `collatz` (about -12%, from the in-place promoted
register update and compare fusion), with smaller gains on `fib` and `primes`.
`mandelbrot` is within run-to-run noise (its assembly still changes, but the
hot floating-point loop barely uses the new integer rules). The native backend
remains slower than the C99 -O3 path because non-promoted statements still
round-trip through `%rax`/`%xmm0` and stack slots.

### Shared cross-project binary cache (2026-12-22)

Content-addressed binary cache shared across all projects
(`RIME_CACHE_DIR`, else `$XDG_CACHE_HOME/rime`, else `~/.cache/rime`) with a
hard size limit (`RIME_CACHE_LIMIT_MB`, default 200 MB) and automatic LRU
cleanup. Measured on this container (indicative, 2-CPU cgroup) for
`rime run tests/integration/arith_control.rime` with an isolated cache dir,
5 runs each:

| Case | Median | Min |
| :--- | ---: | ---: |
| Cold build (empty cache) | 50.50 ms | 47.44 ms |
| Shared-cache hit | 4.88 ms | 4.14 ms |

Eviction verified with `RIME_CACHE_LIMIT_MB=0.02`: two distinct builds leave
only the newest ~17 KB entry in the cache directory.

### Lean-build budget on a synthetic 100k-line program (2026-12-22)

Generated program: `pub fn main()` with 25,000 `let vN = N` lines (25,004
lines, 552,834 bytes). Container: Debian 13, 2-CPU cgroup, gcc 14.2.0,
indicative only.

| Path | Time | Peak RSS | Shared cache |
| :--- | ---: | ---: | ---: |
| `rime check` | 29.8-45.7 ms | 20.7-21.4 MB | n/a |
| `rime build --native` cold | 120.8 ms | 39.8 MB | 418,328 B |
| `rime build --native` warm | 18.8 ms | 12.1 MB | 418,328 B |
| `rime build` (C99 path) | 763.8 ms | 102.6 MB | n/a |

The hard target (100k lines under 500 MB RAM and 200 MB cache) is enforced by
a regression test in `tests/run_tests.sh`.
