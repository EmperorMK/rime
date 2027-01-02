# Rime Programming Language

[![CI](https://github.com/EmperorMK/rime/actions/workflows/ci.yml/badge.svg)](https://github.com/EmperorMK/rime/actions/workflows/ci.yml)

> A systems programming language with a zero-dependency C++20 compiler, direct native x86-64 and AArch64 backends, and an ISO C99 fallback. No GC, no LLVM; concurrency defaults to pthread tasks with an experimental opt-in cooperative/worker scheduler shared by the C99 and native runtimes: memory safety and data-race freedom are decided at compile time.

**Rime** is a ground-up, GC-free, native, compile-time memory-safe and data-race-free general-purpose systems programming language. It combines Mutable Value Semantics (second-class projections), affine ownership, scoped regions, runtime-optional structured concurrency, and a dual-tier backend architecture (ISO C99 bootstrap backend plus direct native x86-64 and AArch64 backends) in which every integration program is verified byte-identical on both backends.

> **Status:** `rime 0.1.0-stable`, in active development (see [`ROADMAP.md`](./ROADMAP.md)). `build/rime` 2,755,072 bytes, zero warnings; **425/425 tests passing** locally with gcc 14.2 and clang (389/389 when clang is absent). Extension `.rime`, CLI `rime`, zero-dependency C++20 host (`g++ 14.2.0` bootstrap), unified CLI (`init`, `build`/`run`/`check`, `debug`, `profile`, `publish`, `fmt`, `lint`, `doc`, `test`, `lsp`, `doctor`, `--version`, MIR, optimizer, `--native`/`--arch x86_64|aarch64`/`--os linux|macos|windows`/`--emit-c`/`--emit-h`/`--emit-asm`/`--emit-native-runtime`/`--lib`/`--shared`/`--scheduler=pthread|coop|workers`).
>
> **Docs:** [`DOCS.md`](./DOCS.md) reading path • [`DIAGNOSTICS.md`](./DIAGNOSTICS.md) code reference • prebuilt binaries with SHA-256 checksums and GitHub build provenance attestations on [`releases`](https://github.com/EmperorMK/rime/releases).

## How the compiler works

```
.rime source
  → lexer → parser → resolver → ownership / MVS checks
  → MIR: flat-arena IR, verifier, optimizer
       (inlining, strength reduction, copy propagation,
        loop-invariant promotion, peephole passes)
  → native backends: x86-64 direct asm (System V AMD64 on Linux and macOS, full integration coverage); AArch64 direct asm (AAPCS64 on Linux and macOS arm64, full integration coverage)
  → ISO C99 backend: bootstrap path and parity oracle
  → runtime helpers: regions, channels, atomics, vec/map, arena
```

The native backends decline with a diagnostic instead of miscompiling, and the driver falls back to C99 with a note. On Linux x86-64, Linux arm64, macOS x86-64, macOS arm64, and Windows x86-64 (MSYS2), all 64 runnable `tests/integration/` programs compile natively with zero declines and match C99 byte-for-byte (`tests/native_sweep.sh` on Linux x86-64; `tests/aarch64_native.sh` under cross-build + QEMU or natively on Linux arm64; `tests/macos_native.sh` on macOS; `tests/windows_native.sh` on Windows; and the `native-aarch64`, `native-macos`, and `native-windows` CI jobs). Those hosts default to their native backend in Debug and Release; other hosts default to portable C99. `--emit-asm` can cross-emit Linux ELF, macOS Mach-O, or Windows COFF assembly for x86-64 and AArch64 with `--os linux|macos|windows` and `--arch x86_64|aarch64`; `rime --emit-native-runtime` prints the companion C runtime that must be compiled and linked with manually assembled output; `tests/macho_cross.sh` and `tests/windows_cross.sh` assemble every integration program for both macOS architectures and both Windows COFF architectures (Windows AArch64 native execution is not CI-run).

## Measured (2026-12-29, 2-CPU container, indicative)

Native vs `gcc -O3` C, interleaved 9-run medians; outputs match on all five:

| Workload | C99 path / C | native / C |
| :--- | ---: | ---: |
| fib | 0.94x | 1.04x |
| primes | 1.13x | 0.95x |
| collatz | 1.01x | 0.89x |
| mandelbrot | 1.00x | 1.51x |
| match_eval | 0.59x | 0.83x |

Recorded cross-language run (2026-12-22, Go/Rust/Zig): cold build 91–130 ms vs Go 362–539 / Rust 310–413; compiler peak RSS 26–29 MB vs 63–68 / 141–145; output binary 15.6 KB vs ~2.1 MB / ~11 MB. Protocol, wins and losses: [BENCHMARKS.md](./BENCHMARKS.md).

## Build & Test
```bash
git clone https://github.com/EmperorMK/rime && cd rime
make        # builds build/rime (-std=c++20 -Wall -Wextra -Werror -O2)
make test   # builds build/rime + build/rime-san (ASan+UBSan) and runs the test suite
make install PREFIX=/usr/local  # installs build/rime into $(PREFIX)/bin (supports DESTDIR)
./build/rime doctor  # checks compiler, optional tools, cache, and registry configuration
./build/rime build tests/integration/hello.rime --native --arch aarch64 --cc aarch64-linux-gnu-gcc -o /tmp/hello-aarch64  # cross-build native AArch64
# Shared build cache (default ~/.cache/rime or $XDG_CACHE_HOME/rime):
#   RIME_CACHE_DIR override, RIME_CACHE_LIMIT_MB hard limit (default 200 MB, LRU cleanup)
./build/rime run tests/integration/modules_stdlib.rime
./build/rime run tests/integration/modules_stdlib.rime --native  # native x86-64 backend path
./build/rime run tests/integration/cli_args.rime -- alpha beta  # argv via main(args: Args)
./build/rime run tests/integration/file_io.rime  # file_open/read/write/close + std.fs helpers
./build/rime run tests/integration/string_dynamic.rime  # dynamic String + alloc.string helpers
./build/rime run tests/integration/extern_c.rime
./build/rime run examples/graph_bfs.rime
./build/rime fmt --check tests/integration/hello.rime
./build/rime lint tests/integration
./build/rime --emit-h examples/http_handler.rime -o /tmp/http_handler.h
./build/rime build /tmp/lib.rime --lib -o /tmp/librime_example.a
```

## Workable Targets (Honest Scope)
- **~10× faster *incremental* compile time** vs. typical Rust workflows (function-level query caching, flat `uint32_t`-indexed arena IR, no token-stream proc-macros, non-LLVM Debug/Dev backend).
- **3–10× lower peak compiler RAM** in Debug/Dev builds (zero-copy lexing, flat arena IR, no LLVM heap in Debug, selective specialization).
- **Workload-specific runtime gains (10×+)** where scoped arena/region allocation, layout control, or contention elimination apply — and Release `-O3` parity/superiority target vs. Rust/C/C++ once LLVM lands. *(Not claiming blanket 10× scalar runtime speedup or 10× cold LLVM Release compile speed.)*

## Advantages over Rust and Go

Rime targets the intersection of **Rust-class compile-time memory and data-race safety**, **zero mandatory GC**, **a fast, low-memory compiler**, and **everyday ergonomics without a lifetime-annotation wall**. Improvements stay on these axes rather than changing direction.

**Compared to Rust:**
- **No lifetime annotations:** Mutable Value Semantics with second-class projections (`read`/`inout`/`move`) and affine ownership instead of `'a` parameters and borrow-checker choreography, while keeping compile-time memory safety.
- **First-class scoped regions:** `region r { ... }` with `Ref<r, T>` gives bump allocation, O(1) bulk free, and legal cyclic graphs without `'static`, `Arc` or `unsafe`.
- **Structured concurrency by construction:** child tasks are lexically bound to a parent scope, so they can borrow stack and region data without `'static` or `Arc`.
- **Fast, low-memory frontend:** no LLVM in the Debug/Dev path, flat `uint32_t` arena IR, no token-stream proc-macros, function-granular query caching.
- **Direct C interop:** `extern "C"`, `@c_include`, `cstr`, function pointers and layout-pinned structs without bindgen-style glue.

**Compared to Go:**
- **No GC; pthread concurrency by default with an experimental opt-in cooperative/worker scheduler:** affine ownership, scoped regions and deterministic drop give predictable latency and peak memory. `--scheduler=coop` and `--scheduler=workers` use a shared scheduler core on both C99 and native backends for task/scope/channel operations (POSIX `ucontext`, Windows fibers); blocking I/O under a native custom scheduler still falls back to the C99 runtime until native blocking adapters land.
- **Static data-race freedom at compile time,** where Go detects races at runtime with `-race`.
- **Value types, ADTs with exhaustive `match`, generics, `T?`/`Result` + `?`**, and direct C ABI interop without cgo call overhead.
- **Tiny native binaries** (15.6 KB, dynamically linked against libc) and a small compiler footprint.

**Recorded measurements** (`BENCHMARKS.md`, 2026-12-22, five small benchmark programs in a 2-CPU Podman container; indicative only. Go/Rust/Zig toolchains are not installed in the current container, so these are the recorded numbers, not re-run):

| Metric | Rime | Go | Rust |
| :--- | ---: | ---: | ---: |
| Cold build (ms) | 91–130 | 362–539 | 310–413 |
| Compiler peak RSS (MB) | 26–29 | 63–68 | 141–145 |
| Output binary (KB) | 15.6 | ~2,157 | ~11,123 |
| Runtime, median of 5 (ms) | fib 6.77, primes 8.25, collatz 258.5, mandelbrot 10.35, match_eval 2.58 | fib 14.83, primes 8.81, collatz 248.8, mandelbrot 11.91, match_eval 3.11 | fib 7.89, primes 8.81, collatz 122.6, mandelbrot 12.94, match_eval 2.37 |

- Runtime is parity with Rust on 4 of 5 workloads and a clear loss on `collatz` (Rime and gcc-compiled C are ~2x slower than LLVM-backed Rust/Zig; this is inherited gcc codegen).
- The Rime build time above includes the `gcc` invocation of the C99 bootstrap backend; the Rime frontend itself is sub-millisecond, and a cached incremental rebuild of the same project took 3.7 ms (vs. 132.5 ms cold).
- Fresh 9-run interleaved Rime vs `gcc -O3` C harness (2026-12-29, outputs match on all five): the C99 path tracks C on the larger workloads (`fib` 0.94x, `primes` 1.13x, `collatz` 1.01x, `mandelbrot` 1.00x) and is 0.59x on the sub-2 ms `match_eval`; the native x86-64 backend is faster on `collatz` (0.89x), `match_eval` (0.83x) and `primes` (0.95x), near parity on `fib` (1.04x), and slower on `mandelbrot` (1.51x).
- **Current limits (`rime 0.1.0-stable`):** package manager supports path dependencies, local/static HTTP(S) registries with semver constraints unified across the dependency graph, a checksummed `rime.lock`, `rime publish` to local or authenticated HTTP(S) registries, and a reference hosted registry server (`tools/registry_server.py`); there is no global public registry service. Module-owned functions, constants, structs, and enums are scoped per module; duplicate exports can coexist via selective `use` imports or `module.fn()` qualification. Non-awaited `async fn` calls return lazy `Task<T>` futures that run only when awaited or joined; directly awaited calls run on the current task. Native x86-64 and AArch64 backends cover complete 64/64 integration runs on Linux x86-64, Linux arm64, macOS x86-64, macOS arm64, and Windows x86-64 (MSYS2), with Windows AArch64 COFF assembly cross-checked. It also has optional GPG release signing (`SHA256SUMS.asc`), reproducible builds via `--reproducible`, native DWARF variable/type info on ELF/Linux, Mach-O/macOS, and COFF/Windows, `rime debug`/`rime profile` workflows, and no LLVM Release backend. See `KNOWN_LIMITATIONS.md`.
- **Tests:** `bash tests/run_tests.sh` reports 425 passed, 0 failed with `clang` installed (389 passed, 0 failed when `clang` is absent).
- **Release verification:** `SHA256SUMS` covers all five release binaries. Each binary and `SHA256SUMS` has a GitHub build-provenance attestation; optional GPG signing adds `SHA256SUMS.asc`. Verify with `tools/verify_release.sh <dir>` or `gh attestation verify <artifact> --repo EmperorMK/rime`.

## Key Documents
- **Core specs:** [`LANGUAGE_SPEC.md`](./LANGUAGE_SPEC.md), [`TYPE_SYSTEM.md`](./TYPE_SYSTEM.md), [`MEMORY_MODEL.md`](./MEMORY_MODEL.md), [`CONCURRENCY_MODEL.md`](./CONCURRENCY_MODEL.md)
- **Proposals & research:** [`docs/SYNTAX_PROPOSAL.md`](./docs/SYNTAX_PROPOSAL.md), [`docs/RESEARCH.md`](./docs/RESEARCH.md), [`LANGUAGE_COMPARISON.md`](./LANGUAGE_COMPARISON.md), [`COMPILER_OPTIONS.md`](./COMPILER_OPTIONS.md), [`docs/TECHNICAL_RISKS.md`](./docs/TECHNICAL_RISKS.md), [`docs/TECHNICAL_PROPOSAL.md`](./docs/TECHNICAL_PROPOSAL.md)
- **Project Tracking:** [`ROADMAP.md`](./ROADMAP.md), [`DECISIONS.md`](./DECISIONS.md)
- **Working Examples:** [`examples/`](./examples/) (all six compile and run; verified by `make test`)
