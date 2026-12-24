# Engineering Roadmap — Rime

> Policy: Sequential phase gates. Never mark a phase complete until its acceptance criteria are verified. Never claim planned features as implemented.

---

## Status Legend
- **Done** — Completed with recorded evidence.
- **In Progress** — Active work.
- **Planned** — Not started.

---

## Phase 0: Environment & Research — **Done** (2026-12-21)
- [x] Inspect host OS, CPU, RAM, disk, and installed toolchains (`g++ 12.2.0`, `gcc 12.2.0`, `GNU ld 2.40`, `make`, `git`, `python3`, `node`, `bun`).
- [x] Research Rust, Zig, Vale, Hylo (MVS), Swift (Embedded/ownership), Carbon, Koka/Perceus, Lean 4, Lobster, Tofte–Talpin, Cyclone, RustBelt.
- [x] Identify 5 highest-leverage opportunities to improve on Rust (`RESEARCH.md`).
- [x] Evaluate LLVM, Cranelift, MLIR, QBE, and C99 bootstrap + compiler implementation languages (`COMPILER_OPTIONS.md`).
- [x] Document risks and unresolved questions (`TECHNICAL_RISKS.md`).
- [x] Finalize name (**Rime**, `.rime`), workable 10× targets, and approve ADRs 0001–0006 (`DECISIONS.md`).

## Phase 1: Language Specification — **Done** (2026-12-21)
- [x] `LANGUAGE_SPEC.md` — Goals, non-goals, workable 10× targets, primitives, overflow policy, `Result`/`?`, modules, `comptime`, profiles.
- [x] `TYPE_SYSTEM.md` — Product/sum/ADT types, exhaustive `match`, generics/traits/const generics, markers, targeted 5-effect system, bidirectional local inference.
- [x] `MEMORY_MODEL.md` — All 14 required memory rules + minimal formal core calculus (MVS + affine + scoped regions + opt-in `Shared`/`Pool` + `unsafe`).
- [x] `CONCURRENCY_MODEL.md` — Structured `scope`, stackless `async` state machines, runtime-optional execution, cancellation, channels, sync.
- [x] `SYNTAX_PROPOSAL.md` — Original Rime syntax, ASI/parser simplicity analysis.
- [x] Six experimental validation programs in `examples/` (`cli_parser.rime`, `arena_ast.rime`, `graph_bfs.rime`, `worker_pool.rime`, `custom_allocator.rime`, `http_handler.rime`).
- [ ] Unresolved items carried forward for empirical compiler validation (documented in `LANGUAGE_SPEC.md §8`).

## Phase 2: Compiler Foundation — **Done** (2026-12-21)
Implemented `rime` (`build/rime`, 218 KB) in zero-dependency C++20 (`g++ 12.2.0`, `-Wall -Wextra -Werror`, ASan/UBSan clean):
- [x] `compiler/diagnostics/` — Compact `Span`, O(log L) line/col mapping, caret diagnostics with help hints.
- [x] `compiler/lexer/` — Zero-copy tokenizer, nested block comments, newline tracking, rejects `'lifetime` sigils.
- [x] `compiler/ast/` — Flat `uint32_t`-indexed arena AST (`AstArena`) + `--ast` dumper.
- [x] `compiler/parser/` — Fault-tolerant recursive-descent + Pratt parser (`fn`, `struct`, `enum`, `const`, `let`/`var`, `if`/`else`, `while`, `loop`/`break`/`continue`, `inout`/`read`/`move`).
- [x] `compiler/semantic/` — Name resolution, scoping, primitive/struct/enum types, `let`-immutability enforcement, explicit call-site `inout` check, basic `const` eval.
- [x] `compiler/backend/` — Pluggable `Backend` interface + `C99Backend` (`gcc -std=c99` bootstrap).
- [x] `compiler/driver/main.cpp` — `rime` CLI (`build`, `run`, `check`, `--tokens`, `--ast`, `--emit-c`, `--dev`, `--release`).
- [x] `tests/run_tests.sh` — **17/17 passing** (integration + negative diagnostics + CLI smoke + ASan/UBSan).

## Phase 3: Type System — **Done** (2026-12-21)
Implemented in `compiler/` with per-function `BodyMeta` and strict ISO C99 lowering (zero GCC warnings, ASan+UBSan clean):
- [x] Payload-bearing ADTs (`enum` with unit & payload variants) and tagged union lowering.
- [x] Expression-oriented exhaustive `match` (wildcards, bindings, literals, `Enum.Var(x)`, or-patterns `|`, guards `if cond` with `_done` fallthrough flag, `E0320` non-exhaustive errors, `W0321` unreachable-arm warnings, `E0326` arm type checks).
- [x] Built-in `Option<T>` (`T?` + `Some`/`None`), `Result<T, E>` (`Ok`/`Err`), bidirectional inference, and postfix `?` propagation (`E0305`/`E0306`/`E0307`).
- [x] Generic structs & functions with call-site type inference, explicit `f<T>(x)`, and deduplicated monomorphization.
- [x] `trait` / `impl Trait for Type` with conformance verification (`E0316`/`E0317`), static method dispatch (`read self` / `inout self`), and verified generic trait bounds (`E0312`).
- [x] Deterministic, step-limited `comptime fn` & `comptime { ... }` evaluator (`E0330` loop cap).
- [x] Reachable-function emission from `main` (eliminates dead code & unused `comptime fn` C warnings).
- [x] `tests/run_tests.sh` — **32/32 passing** (7 integration × 2 builds + 15 negative + 3 CLI checks).

## Phase 4: Ownership & Memory Safety — **Done** (2026-12-21)
Implemented in `compiler/ownership/` (`build/rime`, 473 KB, zero C++ / C99 warnings, ASan+UBSan clean):
- [x] Flow-sensitive affine move & partial-move tracking (`E0401` use-after-move, `E0402` double-move, `E0403` outer move in loop, `E0404` partial-move conflict, `E0405` move out of borrowed parameter), with conservative branch joins and `var` re-initialization.
- [x] Place-path exclusivity / aliasing checker on calls & methods (`E0410` overlapping `inout`/`inout`, `E0411` overlapping `inout`/`read`), permitting disjoint struct fields (`inout p.x`, `inout p.y`).
- [x] Scoped regions (`region r { ... }`, `r.alloc(val)`, `p.read()`, `p.write(val)`) backed by an ISO C99 chunked bump arena (`rime_arena`) freed on block exit, early `return`, and loop `break`/`continue`, with generative `Ref<r, T>` escape checks (`E0420` return/tail escape, `E0421` outer/non-enclosing store).
- [x] Built-in `Drop` trait with deterministic LIFO drop planning across block exit, early `return` (excluding directly returned locals), loop `break`/`continue`, and live `var` overwrite (evaluating RHS first).
- [x] `unsafe fn` / `unsafe { ... }` boundary enforcement (`E0430`) and transitive fixpoint effect contracts (`E0431` `@noalloc`, `E0432` `@noio`, `E0433` `@pure`), including implicit `Drop::drop` effects.
- [x] `tests/run_tests.sh` — **49/49 passing** (9 integration × 2 builds + 15 negative + 13 adversarial memory-safety + 3 CLI checks).

## Phase 5: Intermediate Representation & Backend Architecture — **Done** (2026-12-21)
Implemented in `compiler/mir/` and `compiler/backend/` (`build/rime`, 630 KB, zero C++ / C99 warnings, ASan+UBSan clean):
- [x] Flat `uint32_t`-indexed Mid-Level IR (`MirProgram`, `MirFn`, `MirBasicBlock`, `MirLocal`, `MirPlace`, `MirRvalue`, `MirStmt`, `MirTerminator`) + `dump_mir`.
- [x] AST-to-MIR lowering (`compiler/mir/lower.cpp`) for reachable concrete functions, short-circuit `&&`/`||` CFGs, guarded `match` CFGs, `TryExpr` (`?`) early-return CFGs, `comptime` constants, `RegionExpr`/`RegionAlloc`/`RegionRead`/`RegionWrite`/`RegionFree`, `UnsafeExpr`, and deterministic `Drop` insertion.
- [x] Structural MIR verifier (`verify_mir`) validating entry blocks, terminators, jump/call targets, and local bounds pre- and post-optimization.
- [x] Profile-driven MIR optimizer (`compiler/mir/opt.cpp`): constant folding/propagation, copy propagation, branch folding, empty-goto jump threading, unreachable block pruning, and dead pure-assignment elimination (`Debug`: verify only; `Dev`: 1 pass; `Release`: fixpoint up to 8 iterations).
- [x] Pluggable `MirBackend` interface (`compiler/backend/mir_backend.hpp`) + default `MirC99Backend` (`compiler/backend/mir_c99_backend.cpp`), keeping legacy AST C99 backend behind `--legacy-c99` for parity testing.
- [x] CLI flags `--mir-raw`, `--mir`, `--stats` (per-phase ms timings + `getrusage` peak RSS + MIR delta), `--dev`, `--release`, and `--legacy-c99`. Measured on `mir_opt.rime`: **0.33 ms** compiler time (67.62 ms `gcc` backend), **6.1 MB** peak RSS, `blocks 22->20`, `stmts 22->14`.
- [x] `tests/run_tests.sh` — **55/55 passing** (10 integration × 2 builds + 15 negative + 13 adversarial memory-safety + 7 CLI/parity checks).
- [ ] Deferred (host constraint): Cranelift (Dev) and LLVM (Release) native codegen require external toolchains unavailable in this 4 GiB gVisor host; they plug directly into `MirBackend`.

## Phase 6: Structured Concurrency & Static Data-Race Safety — **Done** (2026-12-21)
Implemented across lexer, AST, parser, resolver, ownership analyzer, MIR, optimizer, and `MirC99Backend` (`build/rime`, 677 KB, zero C++ / C99 warnings, ASan+UBSan clean):
- [x] Structured concurrency syntax & types: `scope name { ... }`, `Task<s, T>` (non-Copy, bound to generative `ScopeExpr`), `Channel<T>` (bounded MPMC handle), and `AtomicI64` (lock-free atomic handle).
- [x] Scope API: `s.spawn(fn_call)`, `s.cancel()`, `s.is_cancelled()`, `h.join()`, plus automatic deterministic join of all unjoined tasks at scope exit and on early `return`/`break`/`continue`.
- [x] Static data-race & concurrency safety checks:
  - `E0501`: overlapping borrows across spawned tasks in the same scope when either is `inout` (disjoint struct fields permitted).
  - `E0502`: `Task<s, T>` handle escape out of owning `scope s` (via `return` or value-position tail expression).
  - `E0503`: non-`Send` values (`Task` handles or inner-region `Ref` handles) sent into `s.spawn`.
  - `E0433`: `EFF_ASYNC` rejected inside `@pure` functions (transitive fixpoint).
  - `E0505`–`E0507`: malformed `spawn`, handle method, and `channel<T>(cap)`/`atomic_i64(init)` calls.
- [x] Runtime-optional ISO C99 backend: emits `<pthread.h>`, `rime_scope`, `rime_task`, bounded MPMC `rime_chan` (`pthread_mutex_t` + 2 `pthread_cond_t`), `rime_atomic_i64` (`__atomic_*` builtins), and per-spawn trampolines **only** when `mir.uses_concurrency` is true, linking `-pthread` only then.
- [x] Safe LIFO cleanup ordering: `ScopeFree` joins all child tasks before `Drop`, `RegionFree`, `ChanFree`, or `AtomicFree` run (and skips freeing returned channel/atomic handles).
- [x] Measured on `channel_atomic.rime --release --stats`: **0.75 ms** compiler time (168.58 ms `gcc -pthread`), **5.4 MB** peak RSS, `blocks 18->15`, `stmts 43->37`, `copies=11`, `dead=6`, `pruned_bb=3`.
- [x] `tests/run_tests.sh` — **66/66 passing** (12 integration × 2 builds + 15 negative + 13 adversarial memory-safety + 7 adversarial concurrency + 7 CLI/parity checks).
- [ ] Deferred beyond Phase 6 foundation: stackless `async`/`await` state-machine lowering and an optional M:N work-stealing scheduler.

## Phase 7: Tooling — **Done** (2026-12-21)
Implemented in `compiler/tooling/tooling.{hpp,cpp}` and wired into `compiler/driver/main.cpp` (`build/rime`, 789 KB, `rime 0.7.0-alpha`, zero C++ / C99 warnings, ASan+UBSan clean):
- [x] `rime init [dir]` — scaffolds `rime.toml`, `src/main.rime`, and `tests/basic_test.rime`.
- [x] Project manifest & incremental build cache — `rime build`/`run`/`check` resolve `rime.toml` (`[package] name/version/entry`, `[build] profile`) and maintain a 64-bit FNV-1a content-hashed build cache under `target/<name>` + `target/<name>.hash` (skips `gcc` on cache hit, reports `cache: hit (<hash>)` under `--stats`).
- [x] `rime fmt <file|dir>... [--check|--write]` — token-preserving canonical formatter (4-space indent, preserves comments & literals verbatim, tight generics/attributes/`T?`, unary vs. binary spacing). Verified `--check` exit codes and idempotency across all 12 integration tests.
- [x] `rime lint <file|dir>...` — full frontend + `W0601` (unused variable), `W0602` (`var` never mutated, tracking `inout` arguments and `inout self`/mutating-handle method calls), `W0603` (naming conventions), `W0604` (empty `unsafe {}`), `W0605` (unreachable code after `return`/`break`/`continue`). Clean (`0 warning(s)`) across all 12 integration tests.
- [x] `rime doc <file|dir>... [-o <out.md>]` — extracts `pub` declarations (`struct`, `enum`, `trait`, `fn`, `const`) with preceding `///`/`//` doc comments, signatures, contracts, and inferred effects into Markdown.
- [x] `rime test [file|dir]` — discovers 0-arg `fn test_*()` functions, synthesizes a temporary runner, executes via `rime run`, and reports `PASS:`/`FAIL:` summary.
- [x] `rime lsp` — stdin/stdout Content-Length-framed JSON-RPC 2.0 Language Server supporting `initialize`, `textDocument/{didOpen,didChange,didClose}` (`publishDiagnostics`), `textDocument/documentSymbol`, `textDocument/hover`, `textDocument/definition`, `shutdown`, and `exit`.
- [x] `tests/run_tests.sh` — **75/75 passing** (12 integration × 2 builds + 15 negative + 13 adversarial memory-safety + 7 adversarial concurrency + 7 CLI/parity + 9 Phase 7 tooling checks).
- [ ] Deferred beyond Phase 7 foundation: remote package registry/resolver, full semantic LSP completion/rename/semantic-tokens, AST-aware line-wrapping formatter, and debugger/profiler DWARF integration.

## Phase 8: Standard Library & Interoperability — **Done** (2026-12-23)
Goal: `core`/`alloc`/`std` modules, C ABI + C header import, static/dynamic libraries, cross-compilation, production examples.

Implemented and verified (`make test` → **256 passed, 0 failed**, 2026-12-23):
- [x] Module system: `use a.b.c` and `use a.b.c.{X, Y}` (`compiler/semantic/modules.{hpp,cpp}`), module resolution relative to the importing file and its ancestors (including `<dir>/stdlib/<path>.rime`), `pub`-only exports, recursive module loading, combined-source parsing so spans stay exact, manifest cache hashes include imported module files.
- [x] `core`/`alloc`/`std` foundation: `stdlib/core/assert.rime`, `stdlib/alloc/arena.rime`, `stdlib/std/io.rime`, `stdlib/std/math.rime`, `stdlib/std/string.rime` (see `stdlib/README.md`).
- [x] C ABI: `extern "C" fn name(params) -> Ret` declarations (no body) with raw C linkage names, MIR + legacy C99 emission of `extern` prototypes, call sites pass `str` as `const char*`, `@c_include("header.h")` emits `#include <header.h>`.
- [x] Static & shared libraries: `rime build file.rime --lib -o libfoo.a` (`cc -c -fPIC` + `ar rcs`), `--shared` (`-fPIC -shared`); library mode exports `pub` functions (`extern` linkage) and omits the C `main` wrapper; `rime --emit-h file.rime -o foo.h` generates a C header; `--cc <compiler>`/`CC` and `--link <lib>` control the C toolchain.
- [x] Formatter handles `use ... { ... }` inline import lists; `rime lint` and `rime test` load modules like the compiler driver.
- [x] Examples: all 6 `examples/*.rime` rewritten in the implemented subset and checked for exact output in `tests/run_tests.sh`; `examples/README.md` updated.
- [x] Tests: `tests/integration/modules_stdlib.rime`, `tests/integration/extern_c.rime`, 6 new negative tests (`E0601`, `E0603` ×2, `E0143`, `E0144`, `E0207`), legacy C99 parity checks, and 5 Phase 8 interop checks (header, static lib, shared lib, legacy lib, exported linkage).
- [x] Cleanup: removed the unrelated leftover React/Vite/Google AI Studio scaffold (`index.html`, `src/`, `package.json`, `metadata.json`, `tsconfig.json`, `vite.config.ts`, `.env.example`); fixed the stale `tests/README.md`, `stdlib/README.md`, `examples/README.md`, and `compiler/README.md`; reformatted `tests/integration` and `examples` with `rime fmt`.
- [x] Cross-compilation matrix: an explicit `--cc <compiler>` or `CC` selects the portable C99 backend (the native backend emits x86-64 only); verified with host `gcc` and `clang` and cross `aarch64-linux-gnu-gcc` on `hello`, `vec_index`, `for_loop` and `modules_stdlib` (both `rime build --cc` and `rime --emit-c | <cc> -std=c99 -Wall -Wextra -pedantic -Werror`), with the aarch64 binaries executed under `qemu-aarch64 -L /usr/aarch64-linux-gnu`. Repeatable via `tests/cross_matrix.sh`. There are no target triples in the compiler itself; cross TLS/OpenSSL linking needs an arm64 OpenSSL sysroot.
- [x] Richer `core`/`std` modules and interop: C ABI `cstr` (with `extern "C"` prototypes and marshalling), function pointers (including `extern "C"` callbacks), and structs by layout via `@c_name`; cross-compilation matrix (`tests/cross_matrix.sh`); `pub(pkg)` package visibility; built-in `str` methods `len`, `is_empty`, `rfind`, `contains`; `core.assert` helpers `assert_eq_str`, `assert_ne_i64`, `assert_ne_bool` (`assert_eq_str` uses content comparison via `rime_str_eq`, verified in the C99 and native backends).
- [x] Known limitations of the current module implementation: flat namespace (two modules cannot export the same name; a module's exported function cannot call a private helper in its own module yet); module diagnostics are rendered against the combined source text.

## Phase 9: Performance & Production Readiness — **In Progress**

Goal: reproducible benchmarks vs. Rust/C/C++/Zig/Go (measuring the workable 10× incremental compile & Debug RAM targets honestly), compiler/codegen optimization, binary size & memory audit, security audit, cross-platform tests, `BENCHMARKS.md`, `SECURITY.md`, `KNOWN_LIMITATIONS.md`.

Done and verified (2026-12-22):
- [x] Dynamic `String`: built-in growable heap string handle (`string_new()`, `string_from(str)`) with methods `.len() -> i64`, `.is_empty() -> bool`, `.push(data: str)`, `.push_char(c: char)`, `.clear()`, `.as_str() -> str`, backed by libc `malloc`/`realloc` in both the C99 and native x86-64 runtimes and freed automatically at scope exit. Stdlib helpers in `stdlib/alloc/string.rime`: `concat(a, b)`, `join3(a, b, c)`, `repeat(s, count)`. Also fixed char literal lowering to populate the constant's numeric value (needed by the native backend). Tests: `tests/integration/string_dynamic.rime`, `tests/negative/string_bad_method.rime`, `tests/negative/string_from_bad_args.rime`, plus CLI/native-parity/strict-C checks in `tests/run_tests.sh`. `make test` → **175 passed, 0 failed**.
- [x] File IO: built-in `File` handle type with `file_open(path, mode)` and methods `.is_open() -> bool`, `.read_line() -> str?`, `.read_all() -> str`, `.write(data) -> bool`, `.flush() -> ()`, `.close() -> ()`, backed by libc stdio in both the C99 and native x86-64 runtimes, with automatic close/free at scope exit. Safe stdlib wrappers in `stdlib/std/fs.rime`: `read_file(path) -> str?`, `write_file(path, contents) -> bool`, `append_file(path, contents) -> bool`. Tests: `tests/integration/file_io.rime`, `tests/negative/file_bad_method.rime`, `tests/negative/file_open_bad_args.rime`, plus CLI/auto-close/native-parity/strict-C checks in `tests/run_tests.sh`. `make test` → **165 passed, 0 failed**.
- [x] CLI argv and stdin into `main`: built-in `Args` handle (`args.len() -> i64`, `args.get(index: i64) -> str?`), `pub fn main(args: Args)` accepted by both backends, built-in `read_line() -> str?` and `read_all() -> str` backed by runtime-managed buffers, and `rime run <file> -- <args...>` forwarding; tests in `tests/run_tests.sh`, `tests/integration/cli_args.rime`, `tests/negative/args_bad_method.rime`, `tests/negative/main_bad_param.rime`.
- [x] `BENCHMARKS.md` with measured build time, compiler peak RSS, runtime (min/median) and binary size for 5 workloads across Rime, C, C++, Go, Rust and Zig, plus frontend phase breakdown and incremental-build numbers. Environment recorded exactly; virtualized-container caveat stated; wins and losses reported honestly.
- [x] Frontend scaling measured: 27,004-line synthetic program -> lex 4.44 ms, parse 9.34 ms, resolve 4.46 ms, ownership 4.73 ms, 20.4 MB peak RSS (roughly linear).
- [x] `SECURITY.md` audit: stack-exhaustion crash on deeply nested input fixed (`E0150` guard + regression test), predictable `/tmp` build paths replaced by a private `mkdtemp` work directory (0700), shell quoting reviewed, comptime step caps confirmed, module import cycles handled. Sanitizer suite (99/99) clean.
- [x] `KNOWN_LIMITATIONS.md` documenting the flat-namespace module model, missing containers/slices, scalar-only C ABI, single-file LSP/doc, POSIX-only host, benchmark caveats, and performance gaps.
- [x] Robustness regression test in `tests/run_tests.sh` (20,000-deep adversarial nesting must report `E0150`).

- [x] Native x86-64 backend: a `MirBackend` implementation that lowers MIR directly to GNU-as assembly, wired into the driver as `--emit-asm` and `rime build`/`rime run --native` (with automatic fallback to the C99 backend when the native backend declines a construct), with differential tests against the C backend in `tests/run_tests.sh`. Covers integers, `bool`, `char`, `unit`, `f32`/`f64`, `str` values (locals, constants, copying, parameters, returns, printing and `==`/`!=` equality), SysV register and stack arguments, local aggregates (structs, enums, `Option`, `Result`) with C-compatible layout and byte-exact copies, by-value aggregate arguments and returns (SysV INTEGER/SSE registers, plus MEMORY-class stack arguments and hidden return pointer for aggregates larger than 16 bytes), `inout` parameters, float and `str` aggregate fields, regions with a native arena runtime and `Drop` calls, and structured concurrency (scopes, tasks/join, bounded channels, atomics, `ScopeSpawn` pthread trampolines, native `.Lrime_*` runtime mirroring the C runtime). All 17 `tests/integration/*.rime` programs and all 6 `examples/*.rime` programs match the C backend; `make test` → **175 passed, 0 failed**. Unsupported payload shapes (aggregate spawn args/returns, aggregate join results, aggregate channel values) fail with a diagnostic instead of miscompiling.

Remaining:
- [x] Random-input fuzzing of `rime check` under ASan/UBSan (`tests/fuzz_check.py`, 1,000 iterations clean after fixing a parser error-recovery loop) and strict `-std=c99 -Wall -Wextra -pedantic -Werror` checks of emitted C under both gcc and clang (all 17 integration programs match; added portable `RIME_UNUSED` attribute on helpers and zero-initialized generated locals). The compiler itself also builds cleanly with clang++ 19.1.7 `-std=c++20 -Wall -Wextra -Werror -O2` and the clang++-built compiler matches g++ output on all 14 programs.
- [ ] Cross-platform testing beyond Linux/x86-64.
- [x] Shared cross-project binary cache: one content-addressed cache shared across all projects (`RIME_CACHE_DIR`, else `$XDG_CACHE_HOME/rime`, else `~/.cache/rime`), hard size limit `RIME_CACHE_LIMIT_MB` (default 200 MB) with automatic LRU cleanup on every store, and automatic lookup/store in `rime build`/`rime run` for ordinary (non-library, non-legacy) builds. Cache hits are skipped under `--stats` so measurements always compile. Covered by tooling checks in `tests/run_tests.sh` (`make test` → **175 passed, 0 failed**).
- [x] Lean-build budget: a synthetic 100k-line program builds with peak RSS under 500 MB and shared cache under 200 MB, enforced on every `make test` (`tests/run_tests.sh`). Measured on this container (indicative): `rime build --native` cold 120.8 ms, 39.8 MB RSS, 418,328 B cache; C99 path 763.8 ms, 102.6 MB RSS.
- [x] Compiler/codegen optimization follow-up from the benchmark findings (build time is dominated by the host C compiler; collatz runtime gap is inherited from gcc codegen). Native x86-64 backend increment (2026-12-24): immediate-operand binary and compound-assign codegen, `movq` for constants that fit in a signed 32-bit immediate, and an extended fixed-point text peephole (fallthrough jump elision, branch inversion, store/reload forwarding for 64-bit/byte/float slots, duplicate load and zero-extension elimination). Measured on this container (indicative): native runtime improved 14% (`fib`), 15% (`primes`), 30% (`collatz`), 47% (`mandelbrot`), 21% (`match_eval`), with identical outputs vs the C99 path. Follow-up increment: register promotion now only targets locals used in at least two basic blocks or inside a loop, so single-block temporaries no longer cost callee-saved save/restore per call (`fib` native 14.59 -> 11.07 ms median, other workloads unchanged within noise, outputs identical). Follow-up increment: scalar `f32`/`f64` locals used across blocks or in loops are promoted into caller-saved `%xmm8`-`%xmm15` with save/restore around calls, plus xmm register-move peepholes (`mandelbrot` native 22.29 -> 20.07 ms harness median, pinned interleaved 26.79 -> 22.69 ms, -15.3%; other workloads emit identical assembly, outputs identical). Follow-up increment: enum unit tags as immediate comparisons, 32-bit `movl`/`movslq` store/reload forwarding, per-function width/range-aware dead stack-store elimination (disabled when frame addresses are taken), read/write-aware integer promotion (single-read/single-write loop temporaries no longer promoted), MIR enum move-alias propagation (`_2 = move _0(op)` removed), and folding of materialized boolean comparisons into direct conditional branches. Pinned interleaved medians: `collatz` -14.8%, `match_eval` -10.9%, `primes` -5.2%, `fib` -5.8% (101-run) / +1.7% (51-run noise), `mandelbrot` within noise; all five outputs identical across C99/old-native/new-native. Follow-up increment: function-text compare/load fusion (`movq X,%rax; cmpq Y,%rax` -> `cmpq Y,X`, `movq X,%rax; cmpq %rax,%rD` -> `cmpq X,%rD`, four-line register compare, `movslq X,%rax; cmpq $imm,%rax` -> `cmpl $imm,X`), direct loading of bare-local integer/float/str/aggregate call arguments into SysV argument registers (skipping scratch stack staging), in-place updates of promoted integer registers (`movq %rX,%rax; <alu>...,%rax; movq %rax,%rX` -> `<alu>...,%rX`, including multi-op chains), and `movq X,%rax; movq %rax,%rY` -> `movq X,%rY` for promoted `%rY`. Pinned interleaved medians (101 alternating runs): `collatz` -12.1%, `match_eval` -15.5%, `fib` -4.0%, `primes` -2.6%, `mandelbrot` +1.3% (noise); all five outputs identical across C99/old-native/new-native. Follow-up increment: binary load-load fusion (`movq X,%rax; movq %rax,%r10; movq Y,%rax; <op> %r10,%rax` -> `movq X,%rax; <op> Y,%rax`, or `movq Y,%rax; subq X,%rax`), in-place ALU chains for any general-purpose target register, load-to-store folding into general registers and stack slots, a conservative `%rax` liveness check (`rax_dead_from`), a straight-line stack store forwarding pass (`forward_stack_stores`) that forwards immediate/register stores into later loads, merges narrow immediate stores and invalidates stale register sources, and a fix to the `setcc` flag-consumer prefix check. Pinned interleaved medians (101 alternating runs): `match_eval` -41.4%, `fib` -1.8%, `primes` -0.6%, `collatz` +0.2%, `mandelbrot` +1.0% (noise); all five outputs identical across C99/old-native/new-native. See `BENCHMARKS.md`.

Float constant pool and float copy-elision increment: `f32`/`f64` constants are emitted in `.rodata` and loaded with one `movss`/`movsd` rip-relative instruction instead of `movl`+`movd` / `movabsq`+`movq`, and `peephole_text` folds float load/binop/compare copies (`movs A,%xmm1; movs B,%xmm0; add/mul %xmm1,%xmm0` -> `movs A,%xmm0; add/mul B,%xmm0`; `sub/div` 4-line form -> `movs A,%xmm0; sub/div B,%xmm0`; `movaps %xmm0,%xmm1; movs C,%xmm0; ucomi %xmm0,%xmm1` -> `ucomi C,%xmm0`; extended collapse for stack/rip-relative sources), guarded by a conservative XMM liveness helper (`xmm_dead_from`). Pinned interleaved medians (101 alternating runs): `mandelbrot` -10.0%, `fib` -0.8%, `primes` +1.2%, `collatz` +0.4%, `match_eval` +0.6% (noise); all five outputs identical across C99/old-native/new-native. See `BENCHMARKS.md`.

Scalar parameter promotion increment: hot 64-bit integer parameters (`i64`/`u64`/`isize`/`usize`) and float parameters (`f32`/`f64`) are now eligible for the existing callee-saved/`%xmm8`-`%xmm15` promotion when used in a loop or at least 3 reads / 2 writes, with the prologue initializing the promoted register directly from the argument register or stack argument slot. Pinned interleaved medians (101 alternating runs): `fib` -1.7%, `match_eval` -0.8%, `primes` +0.1%, `collatz` +0.2%, `mandelbrot` +0.4% (noise); all five outputs identical across C99/old-native/new-native. See `BENCHMARKS.md`.

Call-result promotion fix: scalar call-result stores now use the promotion-aware slot accessor, so call-result temporaries are no longer force-demoted; `match_eval` main promotes `_4`/`_6` to `%r13`/`%r14` and `collatz` main promotes `_4` to `%r14`, removing stack round-trips in both hot loops. Pinned interleaved medians (201 alternating runs): `match_eval` -1.5%, `fib` -1.5%, `primes` -0.1%, `collatz` +0.1%, `mandelbrot` +0.2% (all within noise; `fib`/`primes`/`mandelbrot` binaries identical before and after); all five outputs identical across C99/old-native/new-native. See `BENCHMARKS.md`.

Float promotion expansion: `kMaxFloatPromoted` increased from 8 to 14 by adding `%xmm2`-`%xmm7` when every call in the function passes at most two SSE argument registers (so call argument setup cannot clobber them before the around-call save); promoted float parameters stay in `%xmm8`-`%xmm15` and extra registers require loop use or 3+ references. `mandelbrot` now promotes 14 float locals, removing the `ci`/`zr2`/`zi2` stack round-trips from its inner loop; the other four benchmarks' assembly is byte-identical. Pinned interleaved medians (101 alternating runs): `mandelbrot` -7.9%, `collatz` -0.9%, `fib` +2.7%, `primes` -0.4%, `match_eval` -1.2% (only `mandelbrot` changed); all five outputs identical across C99/old-native/new-native. See `BENCHMARKS.md`.

---

## Session Handover (2026-12-23)
- **Current Phase:** Phase 9 (Performance & Production Readiness) — **In Progress**; Phase 8 (Standard Library & Interoperability) complete.
- **Completed Tasks:** Phases 0–8 complete; Phase 8 delivered module imports `use` + `pub`/`pub(pkg)` visibility, `core`/`alloc`/`std` modules, `extern "C"` + `@c_include` + `cstr` + function pointers + structs by layout (`@c_name`), `--lib`/`--shared`/`--emit-h`/`--cc`/`--link`, cross-compilation matrix, working examples, formatter/lint/test support for modules, built-in `str` methods (`len`, `is_empty`, `rfind`, `contains`), and `core.assert` helpers (`assert_eq_str`, `assert_ne_i64`, `assert_ne_bool`). `build/rime` 994,144 bytes; `make test` → **256 passed, 0 failed** (integration ×2 builds, negative, adversarial memory/concurrency, CLI/parity, tooling, examples, Phase 8 interop, strict C).
- **Remaining Tasks:** Phase 9 (reproducible benchmarks, binary/memory/security audit, `BENCHMARKS.md`, `SECURITY.md`, `KNOWN_LIMITATIONS.md`, cross-platform tests).
- **Known Limitations (Phase 8 scope):** flat namespace for modules; no private module helpers; `rime lsp`/`rime doc` still parse a single file (they do not resolve `use` imports yet); `rime fmt` is token-based; OS-thread `-pthread` concurrency and C99 backend remain current execution targets.
- **Next Recommended Action:** start Phase 9: reproducible benchmark harness and honest baseline measurements, then the binary size and memory audit.
