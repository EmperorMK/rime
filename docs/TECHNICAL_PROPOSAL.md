# Technical Proposal & Recommended Architecture (Phase 0)

> Status: **Phase 0 Deliverable — Awaiting Approval on Core Irreversible Decisions**  
> Date: 2026-12-21  
> Working Name: Provisional (no branding invested until technical foundations are proven).

---

## 1. Executive Summary

This proposal defines the technical architecture, memory model, type/effect system, concurrency strategy, compiler pipeline, and staged execution plan for a native, GC-free, memory-safe, data-race-free general-purpose systems programming language designed to outperform Rust on **developer ergonomics, compilation speed, allocator control, and structured concurrency** while matching or exceeding Rust/C on **runtime performance, memory efficiency, and safety**.

**Feasibility Assessment (Honest Verdict):**
- **Memory safety without GC and with lower friction than Rust:** **Feasible** by centering on Mutable Value Semantics (second-class non-storable projections) + affine ownership + scoped regions, backed by flow-sensitive borrow inference and opt-in `Pool<T>` / `Shared<T>`.
- **Faster compilation than Rust:** **Feasible** via flat arena-allocated IRs, query-based function-granularity incremental compilation, avoiding token-stream proc-macros, selective specialization in Debug builds, and a dual-tier backend (fast Dev backend + LLVM Release backend).
- **Equal or superior runtime speed to Rust/C:** **Feasible in Release mode** via LLVM `-O3`/LTO/PGO, zero-cost abstractions, predictable layouts, explicit SIMD, and region/arena allocation. *Cannot be claimed until verified on bare-metal hardware benchmarks in Phase 9.*
- **Current Environment Readiness:** The host runs Debian 12 on gVisor (2 vCPUs, 4.0 GiB RAM) with `gcc`/`g++` 12.2.0, `GNU ld` 2.40, `make`, `python3`, `node`, and `bun`. `rustc`, `zig`, `go`, `clang`, and `llvm` are not installed. Therefore, Phase 2–4 execution can begin immediately using a **C++20 zero-dependency compiler bootstrapping to C99/GCC**, while Cranelift/LLVM integration and comparative Rust/C/Zig benchmarks require provisioning external toolchains / bare-metal CI.

---

## 2. Recommended Compiler Architecture

### 2.1 Pipeline Stages & Explicit Boundaries

Every stage communicates through immutable, flat, index-addressed arena tables (`uint32_t` IDs, Structure-of-Arrays friendly) with preserved source-span provenance. Zero raw AST pointer graphs. Stages are independently testable as pure transformations.

```text
Source Text (.src — provisional extension)
   │
   ▼
[1] Lexer ──────────────► Token Stream (zero-copy slices + byte spans)
   │
   ▼
[2] Parser ─────────────► Fault-Tolerant AST (flat node arena; LSP-ready from day one)
   │
   ▼
[3] Name Resolution ────► Module Symbol Tables + Resolved AST
   │
   ▼
[4] Lowering to HIR ────► Typed High-Level IR (desugared control flow, provisional IDs)
   │
   ▼
[5] Type Inference ─────► Verified HIR (bidirectional local inference, ADTs, generics, traits)
   │
   ▼
[6] Ownership / Borrow / Region / Effect Analysis (on HIR → CFG-based Analysis IR)
   │    • Law-of-exclusivity check on `inout` projections
   │    • Move / affine resource tracking & deterministic drop insertion
   │    • Escape analysis & scoped region validity proofs
   │    • Effect checking (`mut`, `alloc`, `io`, `async`, `unsafe`)
   │    • Async suspension barrier liveness checks
   │
   ▼
[7] Lowering to MIR ────► Mid-Level SSA-Form IR (explicit drops, layouts, allocators, CFG)
   │
   ▼
[8] Optimization Pipeline (MIR passes)
   │    • Constant folding & typed compile-time evaluation
   │    • Dead-code elimination & branch simplification
   │    • Inlining, devirtualization, & layout niche packing
   │    • Bounds-check elision (from proven ranges/invariants)
   │    • Reuse / drop-specialization for opt-in `Shared<T>`
   │
   ▼
[9] Pluggable Backend Interface (stable MIR contract)
   ├──► Bootstrap Backend (Phase 2–5): C99 emitter → `gcc` (`-O0`/`-O3`)
   ├──► Fast Dev Backend (Target):     Cranelift (Debug / Dev profiles)
   └──► Release Backend (Target):      LLVM (Release / Max / Size profiles, LTO, PGO)
   │
   ▼
[10] Linker ────────────► Native Executable / Static Lib / Shared Lib (C ABI)
```

### 2.2 Why This Architecture Was Selected

1. **Incremental-first & LSP-ready:** Query-based caching keyed by function/item signature hash means editing one function body skips re-checking unrelated callers. Fault-tolerant parsing avoids throwing away the AST on syntax errors.
2. **Backend independence:** Separating verified MIR from codegen ensures we are never locked to LLVM's slow Debug compile times or C99's optimizer blind spots.
3. **Debuggable safety verification:** Running ownership, borrow, region, and effect checks *before* aggressive optimization guarantees predictable, reproducible compiler errors with full provenance spans.
4. **Immediate local executability:** Using C++20 (compiled with `g++ 12.2.0`) + C99 bootstrap backend lets us compile and execute real native binaries on this exact 4 GiB RAM machine without waiting to install or build LLVM.

---

## 3. Recommended Core Language Foundations

### 3.1 Memory Model (Layered Zero-GC Hybrid)
1. **Default — Affine Ownership + Mutable Value Semantics (MVS):**
   - Values have a single owner; assignment transfers ownership (or copies trivially copyable small values).
   - Function parameters default to second-class, **non-storable projections**: `read` (immutable view), `inout` (exclusive mutable projection), `consume` (move ownership in).
   - Because references cannot be stored inside arbitrary structs by default, ordinary code requires **zero `'a` lifetime annotations**.
2. **Systems & Graphs — Scoped Regions / Arenas:**
   - First-class lexical/dynamic regions (`region`) allocate in O(1) and bulk-free deterministically at scope exit.
   - Region-bound handles allow arbitrary cyclic graphs, ASTs, and trees with compile-time non-escape verification.
3. **Explicit Opt-In Shared Types:**
   - `Shared<T>` (reference-counted, Perceus-inspired borrow/reuse optimizations where immutable; atomic variant `AtomicShared<T>` for cross-thread sharing).
   - `Pool<T>` (stdlib generational handle arena for dynamic cyclic structures requiring individual deletion).
4. **Explicit `unsafe` Boundary:**
   - Raw pointers, pointer arithmetic, manual free, FFI calls, and custom allocator internals are confined to `unsafe { ... }` and tracked via the `unsafe` effect.

### 3.2 Type & Effect System
- **Strong static typing** with nominal structs/enums/interfaces, structural tuples, ADTs + exhaustive pattern matching, non-null by default (`T?` niche-packed `Option`), and `Result<T, E>` error handling.
- **Generics** with trait/interface bounds, associated types, and const generics (no full HKTs or dependent types in v1).
- **Bidirectional local type inference** (explicit public signatures, minimal local annotations).
- **Targeted 5-effect system:** `mut`, `alloc`, `io`, `async`, `unsafe`. Inferred internally; enforceable at module/API boundaries (e.g., `@noalloc`, `@pure`).

### 3.3 Concurrency Model
- **Structured concurrency** built into the language (`scope { ... }`). Child tasks are strictly bounded to their parent scope, allowing safe borrowing of parent stack and region memory without `'static` or `Arc`.
- **Stackless state-machine lowering** for `async` functions, decoupled from the scheduler so both runtime-assisted (work-stealing M:N) and runtime-free (embedded/kernel) execution work from the same language code.
- **Static data-race freedom** enforced by affine transfer, immutable sharing, synchronized cell/channel primitives, and thread-safety marker constraints.
- **Cooperative cancellation** propagated automatically along the structured scope tree.

### 3.4 Metaprogramming & Tooling Philosophy
- **Typed, sandboxed compile-time evaluation** on typed IR instead of textual macros or slow token-stream proc-macros.
- **C ABI interoperability** as a first-class feature from Phase 5/8; defer complex bidirectional C++ template ingestion beyond v1.
- **Single integrated toolchain driver** planned for Phase 7 (build, test, fmt, lint, doc, pkg, LSP).

---

## 4. Recommended Implementation Strategy (Immediate Next Steps)

### Proposed Compiler Host Language: **C++20 (Zero-Dependency Subset)**
- Builds cleanly with installed `g++ 12.2.0` (`-std=c++20 -Wall -Wextra -Werror`).
- Memory safety enforced during compiler development via **arena allocation**, **index handles** (no owning raw pointers), and mandatory **ASan + UBSan** CI test runs.
- Fast compile times on 2 vCPUs / 4 GiB RAM.
- Clean C ABI boundary prepared for future Cranelift or LLVM backends.

*(Alternative if you prefer to install a toolchain first: Rust + Cranelift.)*

### Phase Gate to Phase 1 (Language Specification)
Before writing compiler code, **Phase 1** will produce:
- `LANGUAGE_SPEC.md`
- `TYPE_SYSTEM.md`
- `MEMORY_MODEL.md` (including minimal formal core calculus rules)
- `CONCURRENCY_MODEL.md`
- `SYNTAX_PROPOSAL.md` (with 5–6 realistic experimental programs testing readability and ambiguity: CLI parser, HTTP handler, arena AST, graph BFS, concurrent worker pool, custom allocator)

---

## 5. Irreversible Architectural Decisions Requiring Your Approval

Please review and approve (or request revisions to) these **five foundational decisions** before Phase 1 locks the specification and Phase 2 begins implementation:

| ID | Decision | Recommendation | Alternative |
| :--- | :--- | :--- | :--- |
| **D1** | Core Memory Model | **MVS (second-class non-storable projections) + affine ownership + scoped regions** (opt-in `Shared<T>`/`Pool<T>`) | Rust-style first-class lifetime-parameterized references (`'a`) |
| **D2** | Concurrency Architecture | **Structured concurrency + stackless `async` state machines + runtime-optional scheduler** | Mandatory M:N green-thread runtime (Go-style) or executor-agnostic unbundled futures (Rust-style) |
| **D3** | Effect System Scope | **Targeted 5 effects (`mut`, `alloc`, `io`, `async`, `unsafe`)**, inferred internally, optional/enforceable at API boundaries | No effect system (Rust-style separate keywords) OR full algebraic effect handlers |
| **D4** | Compiler Backend Staging | **Pluggable MIR backend: C99/GCC bootstrap → Cranelift (Dev) + LLVM (Release)** | Wait to install LLVM first; OR build custom x86_64 backend from scratch |
| **D5** | Compiler Implementation Language | **Zero-dep C++20** (works immediately on this host with `g++ 12.2.0` + ASan/UBSan) | Provision `rustc`/`cargo` and write compiler in Rust |

Once approved, I will execute **Phase 1 (Language Specification)** and resolve the open questions documented in `TECHNICAL_RISKS.md §2`.
