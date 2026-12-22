# Architecture Decision Records (ADRs)

> All major language, memory-model, compiler, and tooling decisions are recorded here with status, rationale, trade-offs, and test criteria.

---

## ADR-0001: Layered Zero-GC Memory Model (MVS + Affine Ownership + Scoped Regions)
- **Status:** **Accepted** (2026-12-21 — proceeding into Phase 1+)
- **Problem:** Rust achieves strong zero-GC memory safety, but first-class lifetime-parameterized references (`'a`) create high cognitive friction in everyday signatures, closures, and graph structures.
- **Decision:** Default to affine ownership with Mutable Value Semantics (second-class, non-storable projections: `read`, `inout`, `move`) + first-class scoped regions/arenas for graphs/bulk lifetimes + explicit opt-in `Shared<T>` / `Pool<T>` + explicit `unsafe`.
- **Trade-offs:** Eliminates most lifetime annotations and borrow-checker walls in ordinary code; requires ergonomic projection-return rules (`view fn`) and clear region handle APIs for cyclic structures.
- **Verification:** Core calculus in `MEMORY_MODEL.md` + adversarial memory-safety test suite in Phase 4.

## ADR-0002: Runtime-Optional Structured Concurrency
- **Status:** **Accepted** (2026-12-21 — proceeding into Phase 1+)
- **Problem:** Unstructured async tasks require `'static` + `Arc`, suffer cancel-safety bugs, and fragment ecosystems across incompatible executors.
- **Decision:** Make structured `scope` blocks native; lower `async` functions to zero-allocation stackless state machines decoupled from scheduling so both work-stealing app runtimes and runtime-free embedded targets share one model.
- **Trade-offs:** Detached background tasks require explicit top-level scope ownership; state-machine debug info requires deliberate DWARF engineering.
- **Verification:** Borrow-across-`await` negative tests + deterministic single-threaded executor tests + multi-core stress tests in Phase 6.

## ADR-0003: Targeted 5-Effect System
- **Status:** **Accepted** (2026-12-21 — proceeding into Phase 1+)
- **Problem:** Unconstrained side effects obscure allocation, I/O, mutation, async suspension, and unsafe operations; conversely, full algebraic effect handlers add major runtime and diagnostic complexity.
- **Decision:** Track `mut`, `alloc`, `io`, `async`, and `unsafe` only. Infer internally; require explicit `async`/`unsafe` on `pub fn`; enforce `mut`/`alloc`/`io` via opt-in contracts (`@pure`, `@noalloc`, `@noio`, `@effects`). Defer general multi-shot effect handlers.
- **Trade-offs:** Pragmatic safety/auditability without academic continuation overhead or excessive "colored function" boilerplate.
- **Verification:** Effect inference/violation diagnostic tests in Phases 3–4.

## ADR-0004: Pluggable Backend Architecture (C99 Bootstrap → Cranelift Dev + LLVM Release)
- **Status:** **Accepted** (2026-12-21 — proceeding into Phase 1+)
- **Problem:** LLVM delivers best-in-class `-O3` codegen but hurts Debug compile speed and cannot be built from source in this 4 GiB RAM host (nor is it installed). Custom machine-code backends are multi-year distractions prematurely. MLIR adds unnecessary dialect complexity for a general-purpose systems language.
- **Decision:** Define a backend-agnostic SSA MIR interface. Bootstrap immediately with a C99 backend (`gcc 12.2.0`), add Cranelift for fast Debug/Dev builds once toolchain access is provisioned, and add LLVM for Release/Max/Size production builds.
- **Trade-offs:** C99 bootstrap limits custom alias metadata passing and debug stepping fidelity compared to direct LLVM/Cranelift, but unblocks immediate native execution on day one with zero external deps.
- **Verification:** Differential execution tests across backends (Phase 5) and compile/runtime benchmarks (Phase 9).

## ADR-0005: Zero-Dependency C++20 Bootstrap Compiler Implementation Language
- **Status:** **Accepted** (Approved by user 2026-12-21 — D5)
- **Problem:** `rustc`, `cargo`, and `zig` are not installed on the development host; `g++ 12.2.0` is installed. Scripting runtimes (TS/Python) cannot deliver target compiler speed.
- **Decision:** Implement the compiler in a clean, zero-dependency C++20 subset using arena allocation, integer-indexed flat IRs, strict warnings (`-Wall -Wextra -Werror`), and mandatory ASan/UBSan test runs. Expose clean C ABI boundaries for future Cranelift/LLVM integration.
- **Trade-offs:** C++ lacks Rust's built-in compiler memory safety, mitigated via strict arena/index discipline and sanitizers; unblocks immediate Phase 2 implementation with zero installation risk.
- **Verification:** Compiler unit/fuzz tests under `-fsanitize=address,undefined` in Phases 2+.

## ADR-0006: Language Name ("Rime") & Realistic 10× Performance Targets
- **Status:** **Accepted** (Approved by user 2026-12-21)
- **Decision:** Name the language **Rime** (extension `.rime`). Commit to **workable engineering targets** rather than ungrounded marketing claims:
  - **In scope / workable:** ~10× faster **incremental** compile time vs. typical Rust workflows; **3–10× lower peak compiler RAM** in Debug/Dev builds; **10×+ runtime gains only on specific workloads** (e.g., scoped arena allocation vs. per-object heap churn, layout/contention wins).
  - **Explicitly not claimed:** Blanket 10× faster scalar runtime than Rust/C `-O3`, or 10× faster cold Release (`-O3`/LTO) builds through LLVM.
- **Verification:** Reproducible bare-metal benchmark suite in Phase 9 (`benchmarks/README.md`).
