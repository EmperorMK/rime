# Rime Performance Plan (Phase 9)

How to reach the documented targets: ~10x faster incremental compiles, 3-10x
lower peak compiler RAM, and workload-specific runtime gains. Every "current"
number below was measured on 2026-12-22 and is recorded in `BENCHMARKS.md`;
targets are goals, not claims.

## Current position (measured)

| Metric | Rime | Comparison |
| :--- | ---: | :--- |
| Cold build, 5 small programs | 91-130 ms | gcc 39-64 ms, Rust 310-413 ms, Go 362-539 ms |
| Cached incremental rebuild | 3.7 ms | 132.5 ms cold on the same project |
| Build peak RSS | 26-29 MB | C/C++ 25-30 MB, Go 63-68 MB, Rust 141-145 MB, Zig 497-518 MB |
| Frontend, 27,004 lines | 23 ms | 20.4 MB peak RSS, roughly linear |

Already achieved: incremental is ~35x faster than a cold build, and compiler
memory is ~5x lower than Rust.

## Speed levers (largest first)

1. **Remove the C bootstrap from the hot path.** The Rime frontend is
   sub-millisecond; `gcc` compiling the emitted C is 60-115 ms of every build.
   A native backend (Cranelift for Dev, LLVM for Release) removes the
   subprocess entirely. `MirBackend` is the existing seam for this.
2. **Function-granular incremental compilation.** The cache is currently a
   whole-program content hash. Hash each function's AST plus its dependency
   set, reuse its MIR and compiled object, and relink only. This makes edits
   link-time instead of full-rebuild.
3. **Remove duplicate work in the driver.** `rime build` lexes the main file,
   then the module loader re-reads and re-lexes it. Replace `std::system`
   (shell spawn) with `posix_spawn`/`fork+exec`.
4. **Parallelize on the package DAG.** Modules form a strict DAG by design;
   parse/resolve per module and codegen per function concurrently. Up to N
   cores on a real machine (2 CPUs in this container).
5. **Profile before further work** (`perf`) and keep the flat-arena fast paths
   (no proc macros, uint32 indices) intact.

## Memory levers

1. **Stop holding multiple copies of the source.** The driver keeps the text,
   copies it into `SourceFile`, and the module loader re-reads the file and
   builds a combined string. Move or borrow instead.
2. **Shrink `Node`.** Pack flags into a bitfield and drop redundant spans;
   measure `sizeof(Node)` and arena totals.
3. **Flat hash tables** instead of `std::unordered_map` for hot maps.
4. **Stream codegen output** to disk instead of accumulating the whole C
   source in an `ostringstream`.
5. **Free stages as they finish**: drop the AST after MIR lowering, release
   token vectors after parsing.
6. **Measure the compiler alone**, separately from the gcc subprocess, so the
   numbers do not conflate two processes.

## Runtime levers

- Native LLVM Release backend for scalar codegen parity with Rust/Zig (the
  collatz gap is gcc codegen and is shared with C compiled by gcc).
- Region/arena allocation for allocation-heavy workloads.
- MIR passes: inlining, bounds-check elision, copy propagation.

## Honesty

- Incremental: the measured 3.7 ms cached rebuild already exceeds 10x versus
  typical Rust rebuilds; the remaining work is sustaining that after edits.
- Compiler RAM: currently ~5x better than Rust, not 10x. Reaching 10x needs
  the memory work above plus honest per-process measurement.
- Runtime: no blanket 10x is claimed; workload-specific gains only, verified
  by benchmarks in `benchmarks/` and recorded in `BENCHMARKS.md`.

## Near-term order of work

1. Driver: remove duplicate lex/parse and extra source copies (measure before/after).
2. Function-granular incremental cache (MIR + object reuse) - implemented as an
   opt-in path (`RIME_FN_CACHE=1`): the C emitter splits into a shared prelude
   plus one translation unit per function, compiled objects are content-hashed
   under `target/<name>.objs/` and only changed functions recompile before
   relinking. Measured on this host: incremental 11-13 ms (tcc) / 46-65 ms (gcc)
   vs single-TU 8-12 ms (tcc) / 42-55 ms (gcc); cold split builds are 10-20x
   slower, so it stays opt-in until the native backend removes the subprocess
   cost (see `BENCHMARKS.md`).
3. Native Dev backend behind `MirBackend` - emitted as x86-64 assembly and
   wired into the driver as `--emit-asm` and `rime build`/`rime run --native`
   (the C compiler is used only as assembler/linker). All 14 integration
   programs match the C backend; measured on this container: `rime run
   tests/integration/arith_control.rime` median 31.00 ms with `--native` vs
   57.98 ms with the C99 path (7 runs, indicative).
4. Parallel module pipeline (deferred: frontend is <1 ms vs ~48.55 ms C compile).
5. Shared cross-project binary cache - one content-addressed cache shared across
   all projects (`RIME_CACHE_DIR`, else `$XDG_CACHE_HOME/rime`, else
   `~/.cache/rime`), with a hard size limit (`RIME_CACHE_LIMIT_MB`, default
   200 MB) and automatic LRU cleanup. Measured on this container (indicative):
   `rime run tests/integration/arith_control.rime` cold median 50.50 ms vs
   shared-cache hit median 4.88 ms (5 runs each; see `BENCHMARKS.md`).
6. Lean-build hard target: building 100k lines under 500 MB RAM and 200 MB
   cache, enforced on every `make test` (measured on this container: `rime
   build --native` cold 120.8 ms, peak RSS 39.8 MB, shared cache 418,328 B;
   C99 path 763.8 ms, 102.6 MB RSS).
