# Rime Programming Language

> **Status:** Phases 0–8 Complete; **Phase 9 in progress** (module imports `core`/`alloc`/`std`, `extern "C"` C ABI + `@c_include` + `cstr` + function pointers + structs by layout, `pub(pkg)`, static/shared libraries, C header generation, cross-compilation matrix, working examples). `build/rime` 1,729,072 bytes; unified CLI (`init`, `build`/`run`/`check` + `rime.toml` cache + shared cross-project binary cache, `fmt`, `lint`, `doc`, `test`, `lsp`, MIR, optimizer, optional `-pthread` concurrency, `--emit-c`/`--emit-h`/`--emit-asm`/`--native`/`--lib`/`--shared`/`--cc`/`--link`) — zero warnings; **256/256 tests passing**.  
> **Extension:** `.rime` | **CLI:** `rime` | **Compiler Host:** Zero-dependency C++20 (`g++ 14.2.0` bootstrap)

**Rime** is a ground-up, GC-free, native, compile-time memory-safe and data-race-free general-purpose systems programming language. It combines Mutable Value Semantics (second-class projections), affine ownership, scoped regions, runtime-optional structured concurrency, and a dual-tier backend architecture (ISO C99 bootstrap backend plus a direct native x86-64 backend).

## Build & Test (Phase 8)
```bash
make        # builds build/rime (-std=c++20 -Wall -Wextra -Werror -O2)
make test   # builds build/rime + build/rime-san (ASan+UBSan) and runs 256 tests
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

## Phase Status

| Phase | Scope | Status |
| :--- | :--- | :--- |
| 0 | Environment Audit, Research & Architecture | **Done** |
| 1 | Language, Type, Memory, Concurrency & Syntax Specs + 6 Examples | **Done** |
| 2 | Compiler Foundation (C++20 `rime` + C99 Bootstrap) | **Done** |
| 3 | Type System, ADTs, Exhaustive `match`, Generics, Traits, `T?`/`Result`+`?`, `comptime` (32/32 Tests) | **Done** |
| 4 | Ownership, Move, Borrow, Region, Effect & `unsafe` Safety (49/49 Tests) | **Done** |
| 5 | Flat-Arena MIR, Verifier, Optimizer & `MirBackend` (55/55 Tests) | **Done** |
| 6 | Structured Concurrency, Channels, Atomics & Static Data-Race Safety (66/66 Tests) | **Done** |
| 7 | Tooling (`init`, `rime.toml` Build Cache, `fmt`, `lint`, `doc`, `test`, `lsp`) (75/75 Tests) | **Done** |
| 8 | Standard Library & C ABI Interop (modules, `core`/`alloc`/`std`, `extern "C"`, C headers, static/shared libs, examples) | **In Progress** |
| 9 | Performance & Production Readiness (benchmarks, memory/size audit, security audit, cross-platform tests) | **In Progress** |

## Key Documents
- **Phase 1 Specs:** [`LANGUAGE_SPEC.md`](./LANGUAGE_SPEC.md), [`TYPE_SYSTEM.md`](./TYPE_SYSTEM.md), [`MEMORY_MODEL.md`](./MEMORY_MODEL.md), [`CONCURRENCY_MODEL.md`](./CONCURRENCY_MODEL.md), [`SYNTAX_PROPOSAL.md`](./SYNTAX_PROPOSAL.md)
- **Phase 0 Research:** [`RESEARCH.md`](./RESEARCH.md), [`LANGUAGE_COMPARISON.md`](./LANGUAGE_COMPARISON.md), [`COMPILER_OPTIONS.md`](./COMPILER_OPTIONS.md), [`TECHNICAL_RISKS.md`](./TECHNICAL_RISKS.md), [`docs/TECHNICAL_PROPOSAL.md`](./docs/TECHNICAL_PROPOSAL.md)
- **Project Tracking:** [`ROADMAP.md`](./ROADMAP.md), [`DECISIONS.md`](./DECISIONS.md)
- **Working Examples:** [`examples/`](./examples/) (all six compile and run; verified by `make test`)
