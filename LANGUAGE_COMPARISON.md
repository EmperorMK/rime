# Competitive Language Comparison (Phase 0)

> Status: **Phase 0 Complete — Comparative Baseline**  
> Date: 2026-12-21  
> Purpose: Objective, evidence-based comparison of 12 established and emerging languages against the target project's engineering goals. No invented benchmarks or exaggerated claims.

---

## 1. Comprehensive Comparison Matrix

| Language | Memory Model | Safety Guarantee | Runtime / GC | Concurrency Model | Compile Speed | Metaprogramming | C / C++ Interop | Primary Strength | Key Limitation Relative to Our Goals |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Rust** | Affine ownership, borrowing, explicit lifetimes (`'a`) | Compile-time memory & data-race safety (RustBelt core) | Zero mandatory GC | `async/await` + external executors; `Send`/`Sync` | Slow (LLVM + monomorphization; Cranelift helps debug) | Macros & proc-macros (`syn`/`quote`) | Strong C ABI; partial C++ via `cxx`/`bindgen` | Unmatched production safe systems ecosystem | Lifetime/borrow friction, async fragmentation, slow compiles, weak allocator ergonomics |
| **Zig** | Manual + explicit `Allocator` passing; optional safety checks | Spatial/temporal checks in Debug/ReleaseSafe; **not** statically memory-safe | None | Async being redesigned / OS threads / explicit I/O | Fast (self-hosted x86_64 default for Debug ~5× faster than LLVM; LLVM for Release) | First-class `comptime` | Best-in-class C interop (`@cImport`, `zig cc`) | Simplicity, explicit control, cross-compilation, fast debug builds | No compile-time memory safety or data-race prevention |
| **C** | Manual (`malloc`/`free`) | None (UB pervasive) | None | POSIX threads / C11 atomics | Very fast | Preprocessor (textual) | Native ABI standard | Universal ABI, tiny binaries, total hardware control | Systemic memory corruption and concurrency unsafety |
| **C++** | Manual + RAII + smart pointers | Opt-in conventions; not statically safe | None | Threads, atomics, stackless coroutines (C++20) | Very slow (headers, templates) | Templates, `constexpr`/`consteval`, concepts | Native C & C++ | Mature ecosystem, extreme peak performance | Legacy complexity, UB, slow builds, non-enforceable safety |
| **Swift** | Value types + CoW + ARC; noncopyable types & ownership modifiers | Memory safe by default; strict concurrency checking evolving | ARC (lightweight in Embedded Swift) | Native `async/await`, actors, structured concurrency (`TaskGroup`) | Moderate-Slow | Macros, result builders | Good C/Obj-C; growing C++ interop | Best-in-class ergonomics + progressive disclosure to ownership | ARC overhead/unpredictability in general code; non-trivial runtime outside Embedded Swift |
| **Go** | Tracing GC | Memory safe; data races detected at runtime (`-race`), not statically | Concurrent tracing GC + runtime scheduler | Goroutines, channels, `select` | Very fast | Minimal (`go generate`, generics) | Moderate/slow CGo overhead | Simplicity, fast builds, massive concurrency productivity | GC pauses/overhead, weaker low-level control, runtime data races still compile |
| **Vale** | Hybrid Generational Memory (HGM) + region research | Dynamic gen checks + static elimination (not pure zero-cost compile-time) | Minimal (gen counters) | Research/planned (fearless concurrency goals) | N/A (paused development) | Generics | C FFI planned | Innovative escape from borrow-checker walls | Development paused while author explored Mojo/group borrowing; runtime check cost on unelided refs |
| **Odin** | Manual + explicit `context.allocator` (implicit ctx) | Minimal runtime bounds checks; not statically memory-safe | None | OS threads / libraries | Very fast | Minimal, clean | Very good C interop | Pragmatic simplicity, data-oriented design, SIMD built in | No static memory safety guarantees |
| **Carbon** | Incremental C++ migration; memory-safety design in progress (2025+) | Experimental (targeting safe dialect post-0.1) | None | Planned | Designed for speed (LLVM + `SemIR`, Bazel) | Generics + C++ template interop | Flagship bidirectional C++ interop (via Clang) | Seamless migration for huge C++ repos | Experimental (0.1 target late 2026, 1.0 post-2028); inherits heavy C++ interop complexity |
| **OCaml** | Tracing GC + immutable-by-default ADTs | Type & memory safe (OxCaml exploring unboxed/modes/local alloc) | Tracing GC | OCaml 5 multicore domains + algebraic effects | Very fast | PPX, functors, GADTs | C FFI via stubs | Expressive type system, fast compile, clean ADTs/matching | Tracing GC; OxCaml modes still experimental for GC-free systems |
| **Haskell** | Lazy evaluation + tracing GC | Strong static types; pure/monadic effects | Tracing GC + thunk runtime | Green threads, STM | Moderate-Slow | Type classes, GADTs, Template Haskell | C FFI | Cutting-edge type theory & abstraction research | Non-strict evaluation and GC preclude predictable systems latency |
| **Jai** | Manual + explicit allocators + implicit context | Not statically memory-safe | None | Data-oriented, custom jobs | Extremely fast | Arbitrary compile-time execution + AST inspection | Good C interop | Unrivaled compile speed & metaprogramming ergonomics | Closed/unreleased status; lacks static safety guarantees |

---

## 2. Specific Design Lessons Adopted vs. Rejected

### Adopted Lessons
- **From Rust:** Affine ownership by default, zero-cost abstractions, exhaustive ADTs + `match`, explicit `unsafe` boundaries, built-in test/package/doc expectations, actionable compiler diagnostics.
- **From Zig:** Explicit allocator/region passing, dual-tier backend (fast Debug backend + LLVM Release backend), typed compile-time evaluation instead of textual macros, first-class cross-compilation, flat data-oriented IR.
- **From Hylo & Swift:** Mutable Value Semantics (MVS) with second-class non-storable projections (`read`/`inout`/`consume`) to eliminate pervasive lifetime annotations; structured concurrency task groups.
- **From Koka & Lean 4:** Perceus-inspired borrow/reuse optimizations specifically for opt-in `Shared<T>` / immutable values.
- **From Odin & C:** Predictable memory layouts (`repr(C)`), explicit SIMD primitives, zero hidden control flow/allocations.
- **From Go:** Fast developer feedback loop, trivial goroutine-like ergonomic structured spawning, batteries-included core tooling.
- **From OCaml:** Clean algebraic data types, local type inference, ergonomic pattern matching.

### Explicitly Rejected Approaches
- **Global mandatory tracing GC** (Go, OCaml, Haskell): Violates predictable latency, embedded suitability, and peak memory efficiency.
- **Mandatory per-dereference runtime checks** (default Vale HGM): Acceptable only as an explicit opt-in handle type (`Pool<T>`), never as the silent default for safe references.
- **Full bidirectional C++ template/overload ingestion** (Carbon): Multi-year engineering black hole tied directly to Clang; prioritize rock-solid C ABI first, and revisit a focused C++ interop strategy via clean C shims/bindgen in Phase 8.
- **Textual preprocessor / token-stream proc-macros as primary metaprogramming** (C, Rust): Slows compilation and degrades diagnostics; prefer typed compile-time evaluation.
- **Pervasive lazy evaluation / full dependent types / HKTs in v1** (Haskell): Disproportionate complexity and runtime/diagnostic cost relative to practical systems value.
- **Silent unsafety** (C, C++, Zig, Odin, Jai): Violates the core safety-by-default mandate.

---

## 3. Target Competitive Positioning

Our target language does **not** attempt to beat every language on its own narrow niche simultaneously (e.g., matching C's 50-line compiler or Carbon's full C++ AST ingestion). Instead, it targets the uncontested intersection:

> **Rust-class static memory & concurrency safety + zero mandatory GC + Zig-class compile speed & allocator control + Hylo/Swift-class everyday ergonomics (no lifetime annotation wall) + native structured concurrency.**

Success will be judged strictly by reproducible Phase 9 benchmarks against Rust, C, C++, Zig, and Go (see `benchmarks/README.md`).
