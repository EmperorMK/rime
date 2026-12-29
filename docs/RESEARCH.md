# Technical Research Report (Phase 0)

> Status: **Phase 0 Complete — Research Baseline**  
> Date: 2026-12-21  
> Scope: Systems programming languages, memory-management research, type/effect systems, concurrency models, compiler architectures, and the five highest-leverage opportunities to outperform Rust.  
> Note: This document records verified engineering research and literature citations. No unverified benchmarks, fictional capabilities, or speculative performance numbers are claimed.

---

## 1. Development Environment Baseline

Measured directly on the target workspace host on 2026-12-21:

| Attribute | Observed Value | Engineering Implication |
| :--- | :--- | :--- |
| OS / Kernel | `Linux localhost 4.19.0-gvisor x86_64 GNU/Linux` (Debian 12) | gVisor sandbox: syscall microbenchmarks will reflect gVisor overhead, not bare-metal Linux. Cross-host bare-metal benchmarking is required in Phase 9. |
| CPU | 2 vCPUs (`x86_64`, GenuineIntel family 6 model 143; AVX2, AVX-512, AES-NI, BMI2, SHA-NI) | Sufficient for compiler development and small/medium parallel tests; insufficient for high-core-count concurrency scaling benchmarks. |
| Memory | 4.0 GiB RAM (3.4 GiB available), 0 B swap | **Hard constraint:** building LLVM from source is infeasible here. Any local LLVM usage requires prebuilt binaries; heavy LTO or large monolithic C++ TUs must be watched carefully. |
| Disk | 378 GiB available | Adequate for toolchains, test corpora, and artifacts. |
| C/C++ Toolchain | `gcc` 12.2.0, `g++` 12.2.0, `GNU ld` 2.40, `GNU Make` 4.3 | Ready immediately for bootstrapping a native compiler and emitting/compiling C ABI code. |
| Scripting / Runtimes | `git` 2.34.1, `python3` 3.11.2, `node` v22.24.0, `bun` 1.4.5, `tsx` v4.23.15 | Available for test harnesses, benchmark orchestration, and tooling prototypes. |
| Missing Toolchains | `rustc`, `cargo`, `zig`, `go`, `clang`, `clang++`, `llvm-config`, `llc`, `opt`, `lld`, `mold`, `cmake`, `ninja`, `swiftc`, `ocamlc`, `ghc`, `pkg-config` | Cannot run comparative benchmarks against Rust/Zig/Go/Clang or link directly against LLVM/Cranelift until those toolchains are installed or provisioned on CI/benchmark runners. |

---

## 2. Five Highest-Leverage Opportunities to Improve on Rust

Based on comparative analysis of Rust's current architecture (including Polonius Alpha, Cranelift backend progress, and async/borrow-checker friction), these are the five most significant, technically credible opportunities:

### Opportunity 1: Eliminate Everyday Lifetime & Borrow-Checker Friction Without Weakening Soundness
- **Problem:** Rust forces programmers to reason about explicit lifetime parameters (`'a`), aliasing-XOR-mutability conflicts in ordinary code (self-referential structs, graphs, UI trees, lending iterators), and overly conservative lexical/NLL borrow extensions. Even though Polonius Alpha reached Rust nightly in August 2026 (at ~1.4% average wall-time overhead over NLL across the top 20,000 crates), it only solves control-flow precision inside existing Rust borrowing rules—it does not eliminate lifetime annotations in signatures or solve cyclic/graph structures ergonomically.
- **Opportunity:** Combine **second-class, non-storable projections** (inspired by Hylo's Mutable Value Semantics) with **flow-sensitive borrow/lifetime inference** (inspired by Polonius, Lean 4, and Lobster) and **first-class scoped regions/arenas** (Tofte–Talpin / Cyclone). For the rare genuinely shared/cyclic cases, provide explicit, opt-in handle/arena/RC primitives with compile-time escape verification—not pervasive lifetime gymnastics in function signatures.

### Opportunity 2: Sub-Second Incremental & Debug Compilation as a First-Class Architecture Goal
- **Problem:** Rust's compilation speed remains a top developer complaint due to: (a) monomorphization bloat across crate boundaries, (b) heavy LLVM `-O0`/debug codegen overhead, (c) coarse crate-level compilation units, and (d) trait-solver and borrow-checker complexity. `rustc_codegen_cranelift` improves debug builds (typically 20–40% faster wall time, up to ~40% fewer CPU-seconds in rustc tests), and Zig's self-hosted x86_64 backend has demonstrated ~5x faster debug rebuilds by avoiding LLVM in Debug mode.
- **Opportunity:** Architect the compiler around **query-based, function-granularity incremental compilation** from day one, a **compact flat-array semantic IR** (cache-friendly, data-oriented, like Zig's Sema/AIR and Carbon's SemIR), **selective specialization / polymorphic-by-default-when-cold** (avoiding blind full monomorphization in Debug), and a **dual-tier backend** (fast native/Cranelift-class backend for Debug/Dev; LLVM for Release/Max-Opt).

### Opportunity 3: Unified, Runtime-Optional Structured Concurrency (No "Colored Functions" Tax)
- **Problem:** Rust's `async`/`await` relies on manual executor selection (Tokio vs. async-std vs. smol vs. Embassy), ecosystem fragmentation, verbose `Send + Sync + 'static` bounds on spawned tasks, pin-projection complexity for self-referential futures, and cancel-safety footguns (`tokio::select!` dropping half-finished futures).
- **Opportunity:** Make **structured concurrency** a core language construct where child tasks are lexically bounded to a parent scope—sharing the exact same tree hierarchy as stack/region lifetimes. This lets child tasks safely borrow stack and region data without `'static` or `Arc`. Separate the **effect/suspension interface** from the **scheduler**, allowing both a lightweight work-stealing runtime for applications and a zero-heap, runtime-free state-machine lowering for embedded/kernel targets.

### Opportunity 4: Explicit, First-Class Memory Allocators & Arena/Region Control
- **Problem:** Rust's standard library historically assumed a single global allocator (`#[global_allocator]`), making custom allocators, per-request arenas, scratch buffers, and OOM-safe code awkward compared to Zig (`std.mem.Allocator`) and Odin (`context.allocator`). Arena crates (`bumpalo`, `typed-arena`) live outside the type/region system and often collide with borrow-checker invariants.
- **Opportunity:** Make **region/allocator handles** first-class in the type and effect system. Allocation becomes an explicit, inferable, and auditable effect (`alloc`), enabling: (a) deterministic O(1) bulk teardown for request/frame lifetimes, (b) static guarantees for `no-alloc` hot paths and kernels, (c) zero-overhead arena switching, and (d) compiler-verified elimination of dangling arena references.

### Opportunity 5: Pragmatic Compile-Time Execution & Predictable Effect Tracking
- **Problem:** Rust's `const fn` is still heavily constrained compared to Zig's `comptime` or Jai's compile-time execution, forcing developers into brittle, slow procedural macros (`syn`/`quote`) that parse token streams and drastically inflate compile times. Separately, Rust tracks purity/unsafe/async/const orthogonally with different, ad-hoc keywords and rules.
- **Opportunity:** Replace token-stream proc-macros as the default metaprogramming tool with **typed, sandboxed compile-time evaluation** operating directly on the language's typed IR (no separate macro compilation pipeline, no `syn` build tax), paired with a **minimal, practical effect system** tracking the small set of effects that directly enable safety and optimization: `mut`, `alloc`, `io`, `async`, and `unsafe`.

---

## 3. Deep Dive: Memory Management Models

Every candidate model was evaluated against five criteria: (1) compile-time memory safety, (2) zero mandatory GC, (3) runtime overhead, (4) cognitive friction for ordinary code, and (5) suitability for cyclic/graph structures and low-level systems code.

| Model | Representative Languages / Papers | Compile-Time Safety | Runtime Cost | Dev Friction | Cyclic Data | Notes |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Ownership + Lifetimes (Borrow Checking)** | Rust; Cyclone; RustBelt (Jung et al., 2018); Oxide (Weiss et al., 2019); Polonius | Very high (proven sound in RustBelt for core) | Zero for checks | High (explicit `'a`, NLL/graph friction) | Awkward (`Rc<RefCell<T>>`, indices, `unsafe`) | Industry benchmark for zero-cost safety; Polonius Alpha reduces false rejections without removing signature lifetimes. |
| **Strict Mutable Value Semantics (MVS)** | Hylo (formerly Val); Swift value types; Racordon et al. | Very high (second-class non-storable refs) | Zero for `inout`/projections; CoW/copies if escaping | Low (no lifetime annotations in ordinary code) | Needs handles/arenas/explicit indirection | Strongest path to eliminating Rust's lifetime notation while keeping local reasoning and data-race freedom. |
| **Affine / Linear Types** | Austral, Clean, Rust (affine), Linear Haskell | Very high | Zero | Moderate (linear forces explicit consumption) | Difficult without regions/handles | Best as a core substrate for resources (files, sockets, locks, uniquely owned heap buffers). |
| **Region-Based Memory Management (RBMM)** | Tofte & Talpin (1994/1997); Cyclone; MLKit; Rust arenas | High (when statically scoped) | Very low (bump alloc, O(1) bulk free) | Low-Moderate (inferred or explicit scopes) | Excellent within a single region! | Natural fit with structured concurrency and request/frame lifetimes. Pure lexical stacks need growable/dynamic escape hatches. |
| **Garbage-Free RC + Reuse Analysis (Perceus)** | Koka (Reinking et al., PLDI 2021); Lean 4 (Ullrich & de Moura, IFL 2019); Lorenzen & Leijen borrow inference | High (safe memory reuse) | Low-Moderate (RC ops where non-unique; FBIP avoids allocs) | Very low | Needs cycle breaker or weak refs | Excels for immutable/functional DAGs and automatic in-place updates; risk of unpredictable RC drops/pauses in hard real-time systems unless bounded or opt-in. |
| **Compile-Time Ownership Inference** | Lobster (van der Spuy) | High for inferred RC + runtime fallback | Very low in hot paths; RC fallback where ambiguous | Very low | Uses RC/weak refs | Practical demonstration that whole-program/specialized ownership inference eliminates most RC operations automatically. |
| **Generational References / HGM** | Vale (Ovadia) | Hybrid (runtime gen check unless statically proven safe) | Small per-deref check + gen field per object (elidable via regions/analysis) | Low | Very good (no borrow-checker walls) | Note: Vale development experienced pauses while exploring group borrowing; runtime checks conflict with pure zero-overhead targets unless strictly opt-in or statically elided. |

### Synthesis Recommendation (Memory Model)

No single pure academic mechanism wins across every workload. The strongest technically credible architecture is a **layered, zero-GC hybrid anchored in Mutable Value Semantics + Affine Ownership + Scoped Regions**:

1. **Default Layer — Ownership-Inferred Mutable Value Semantics (MVS):**
   - Values are uniquely owned and affine by default (moved on transfer, trivially copied if bitwise-copyable and small).
   - Parameters and local borrows default to **second-class, non-storable projections** (`read`, `inout`, `consume`/`sink`). Because references cannot be stored inside arbitrary structs by default, ordinary code requires **zero lifetime annotations**.
   - Compiler performs flow-sensitive borrow and move inference (NLL/Polonius-class precision) automatically.
2. **Systems & Graph Layer — First-Class Scoped Regions / Arenas:**
   - Lexical/dynamic regions (`region r { ... }`) allocate in O(1) via bump/arena allocators and bulk-deallocate deterministically at region exit.
   - Graphs, trees, cyclic structures, and ASTs live naturally inside a region using typed region handles (region-indexed references or pool indices) that are statically prevented from escaping the region.
3. **Explicit Opt-In Shared Layer — Checked Shared Ownership & Optional Generational Handles:**
   - Explicit `Shared<T>` (atomic/non-atomic RC, with Perceus-style drop/reuse optimizations where immutable) for DAGs crossing unrelated lifetimes.
   - Explicit `Pool<T>` / generational handle utility in stdlib for dynamic cyclic graphs where arena bulk-free is too coarse.
4. **Escape Hatch — Explicit `unsafe` Blocks:**
   - Raw pointers, pointer arithmetic, custom allocator internals, and C FFI are strictly isolated inside `unsafe { ... }` blocks and tracked by the `unsafe` effect so they remain auditable.
5. **No Hidden Garbage Collection & No Silent Runtime Checks:**
   - Zero mandatory tracing GC. Zero silent per-dereference generational checks in safe core code.

> **Irreversible Decision Flag (Approval Required Before Phase 1):** Adopting **second-class non-storable references (MVS) + scoped regions** as the primary safe memory model (rather than Rust-style first-class lifetime-parameterized references `'a`). This fundamentally shapes the type system, AST, HIR, standard library collections, and developer ergonomics.

---

## 4. Concurrency Model Research Findings

Key insights connecting memory safety and concurrency:

1. **Structured Concurrency = Regional Concurrency:** Because child tasks spawned inside a structured `scope { ... }` must terminate before the scope exits, the task tree is isomorphic to the lexical region stack. Child tasks can safely capture `read` references (and disjoint `inout` projections) from parent stack frames without `'static` or `Arc`.
2. **Data-Race Freedom via Affine Ownership + Effect Tracking:**
   - Transferring (`consume`/`move`) an affine value to another task statically revokes access from the sender (zero-copy channel send).
   - Sharing across threads requires immutable/frozen status or synchronized types (atomics, mutex-guarded cells, channels).
   - Non-atomic RC (`Rc`-equivalent) is statically barred from crossing task/thread boundaries via capability/marker traits.
3. **Two-Mode Lowering (Runtime-Assisted vs. Runtime-Free):**
   - Lower `async` functions to **zero-allocation state machines** (stackless coroutines).
   - Decouple suspension from scheduling: applications link the work-stealing M:N scheduler (`std/runtime`), while kernel/embedded targets drive state machines directly with zero heap allocation.
4. **Cancellation Propagation:** Every structured scope owns a lightweight cancellation token/flag checked cooperatively at suspension points and explicitly pollable in tight loops. Because tasks cannot outlive their scope, dropping a scope cancels and *awaits* children—eliminating Rust's silent cancel-safety hazard on detached futures.

---

## 5. Type & Effect System Research Findings

1. **Core Type System:** Strong static nominal types for structs/enums/interfaces; Hindley–Milner-inspired local + bidirectional type inference (avoiding full-program HM overhead on large codebases, keeping inference modular per function signature like Rust/Swift/OCaml-local).
2. **Algebraic Data Types & Exhaustive Pattern Matching:** First-class tagged unions (`enum`) with niche/layout optimization and compile-time exhaustiveness checking.
3. **Generics & Interfaces:** Explicit trait/interface bounds with associated types and const generics. Avoid full higher-kinded types (HKTs) in v1—implementation complexity and error-message degradation outweigh practical benefit for systems workloads. (Re-evaluate GATs once core generics are solid.)
4. **Targeted Effect System (Pragmatic, Not Academic):**
   - Track only five operationally critical effects: `mut`, `alloc`, `io`, `async`, `unsafe`.
   - Infer effects within module bodies; require or allow explicit annotation at public API boundaries (or enforce effect ceilings via attributes like `@noalloc`, `@pure`).
   - Do **not** implement general multi-shot algebraic effect handlers in v1 due to runtime stack-switching/continuation complexity and ABI costs.
5. **Typed Compile-Time Evaluation:** Evaluate pure subsets of the language directly on the typed HIR/bytecode VM at compile time (deterministic, sandboxed, memoized). Zero arbitrary I/O during comptime by default for build reproducibility and security.

---

## 6. Compiler Architecture Insights

Lessons drawn directly from modern compilers:

- **Rust (`rustc`):** Separate HIR → THIR → MIR pipeline makes borrow checking and diagnostics clean, but deep AST/IR allocations and eager monomorphization hurt compile speed. Polonius's 2026 formulation proves flow-sensitive borrow checking can stay within ~1.4% of NLL when engineered cleanly over MIR.
- **Zig:** Flat Structure-of-Arrays (SoA) IR (Ast → ZIR → AIR), semantic analysis tightly integrated with incremental dependency tracking, and optional LLVM backend yielding ~5× faster debug builds via self-hosted x86_64 codegen.
- **Carbon:** Dedicated `SemIR` (flat, dense array of typed instructions) decouples parsing/semantics from LLVM IR and Clang C++ interop.
- **LLVM / Cranelift / MLIR / QBE:** See full comparative evaluation in `COMPILER_OPTIONS.md`.

Key architectural principle adopted: **clean, explicitly versioned stage boundaries with flat/arena-allocated IR nodes, query-driven incremental dependency tracking, and a pluggable backend interface.**

---

## 7. Major Unsolved Developer-Experience Problems

1. **Error Messages in Inferred Systems:** Rich type/ownership/effect inference can produce cryptic "distance-from-cause" diagnostics unless every inferred fact retains provenance spans.
2. **Async Stack Traces & Debugging:** State-machine lowering obscures logical call stacks across suspension points without dedicated DWARF/debug-info metadata.
3. **Incremental Linking Overhead:** Fast frontend compilation is wasted if the system linker (`GNU ld`) dominates rebuild time (mitigation: support `lld`/`mold` when available, and evaluate incremental/object caching).
4. **Build System & C/C++ Dependency Hell:** Integrating existing C libraries seamlessly without complex external build scripts remains a killer feature of Zig (`zig cc`) and a major pain point in Rust (`build.rs` + `-sys` crates).
5. **IDE Responsiveness (LSP):** A batch-only compiler cannot power a great LSP. Fault-tolerant parsing and query caching must be baked into the compiler architecture rather than bolted on later.

---

## 8. Research Bibliography & References

1. **Tofte, M., & Talpin, J.-P. (1994/1997).** *Region-Based Memory Management.* POPL '94 / *Journal of Computer and System Sciences*, 54(2), 205–238.
2. **Grossman, D., Morrisett, G., Jim, T., Hicks, M., Wang, Y., & Cheney, J. (2002).** *Region-Based Memory Management in Cyclone.* PLDI '02.
3. **Jung, R., Jourdan, J.-H., Krebbers, R., & Dreyer, D. (2018).** *RustBelt: Securing the Foundations of the Rust Programming Language.* POPL '18.
4. **Weiss, A., Patterson, D., Matsakis, N. D., & Ahmed, A. (2019).** *Oxide: The Essence of Rust.* arXiv:1903.00982.
5. **Matsakis, N. D. (2018–2026).** *Polonius: A New Borrow Checker for Rust* (and Rust Nightly Polonius Alpha status updates, August 2026, rust-lang.org).
6. **Ullrich, S., & de Moura, L. (2019).** *Counting Immutable Beans: Reference Counting Optimized for Purely Functional Programming.* IFL '19. arXiv:1908.05647.
7. **Reinking, A., Xie, N., de Moura, L., & Leijen, D. (2021).** *Perceus: Garbage Free Reference Counting with Reuse.* PLDI '21 / Microsoft Research TR MSR-TR-2020-42.
8. **Lorenzen, A., & Leijen, D. (2022–2023).** *Optimizing Reference Counting with Borrowing* (Koka runtime / thesis, Utrecht University).
9. **van der Spuy, A. (Lobster Design Notes).** *Memory Management in Lobster: Compile-Time Reference Counting & Ownership Inference.* aardappel.github.io/lobster.
10. **Racordon, D., Buchli, D., & Abrahams, D. (2022–2026).** *Implementation Strategies for Mutable Value Semantics* & Hylo language design documentation (`hylo-lang.org`).
11. **Ovadia, E. (Vale Design Notes).** *Hybrid Generational Memory & Regions in Vale.* `vale.dev` / `verdagon.dev`.
12. **Smith, N. J. (2018).** *Notes on Structured Concurrency, or: Go Statement Considered Harmful.* (Foundational structured concurrency design paper.)
13. **Rust Project (`rustc_codegen_cranelift` & T-perf reports, 2025–2026).** Dataflow optimization (`EverInitializedPlaces`), Polonius Alpha benchmarks, and Cranelift compile-speed measurements.
14. **Zig Software Foundation (2025–2026).** Self-hosted x86_64/AArch64 backend status, LLVM optionality, and incremental compilation architecture (`ziglang.org`).
15. **Carbon Language Project (2025–2026).** Carbon roadmap, `SemIR` architecture, C++ interop milestones, and 2025 memory-safety strategy (`carbon-lang.dev`).
16. **Swift Language Evolution (2024–2026).** Noncopyable types, ownership modifiers (`borrowing`/`consuming`), and Embedded Swift.
17. **QBE Compiler Backend Documentation.** `c99.me/compile` (~14k LoC C99 SSA backend).
18. **Bytecode Alliance — Cranelift.** `cranelift.dev`, `regalloc2`, and ISLE instruction selection framework.
19. **LLVM & MLIR Projects.** `llvm.org`, `mlir.llvm.org`.
