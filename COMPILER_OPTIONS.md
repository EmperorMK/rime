# Compiler Backend & Implementation Language Options (Phase 0)

> Status: **Phase 0 Complete — Decision Analysis**  
> Date: 2026-12-21  
> Constraints: Local host has 2 vCPUs, 4.0 GiB RAM, `gcc`/`g++` 12.2.0, `GNU ld` 2.40, `node`/`bun`/`python3`. LLVM, Clang, Rust, Zig, Go, and Cranelift are **not** currently installed.

---

## 1. Compiler Backend Comparison

Evaluated across the six criteria that determine whether we can simultaneously hit **fast compilation** and **Rust/C-beating runtime performance**:

| Criterion | LLVM | Cranelift | MLIR | QBE | C99 / GCC Codegen (Bootstrap) | Custom x86_64/AArch64 Backend |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Debug Compile Speed** | Slow (even at `-O0`, heavy IR setup) | **Fast** (20–40% faster wall time, up to ~40% less CPU in `rustc_codegen_cranelift`) | Slow (adds dialect lowering overhead before LLVM) | **Very Fast** (~14k LoC C99, single-pass feel) | Moderate (reuses `gcc`/`clang` C frontend) | **Fastest** (~5× faster than LLVM in Zig Debug builds) |
| **Release Code Quality** | **Best-in-class** (auto-vec, LTO, PGO, polyhedral/loop opts) | Good (~80–90% of LLVM `-O3`; `regalloc2` + ISLE e-graphs) | Best for tensor/loop domains; lowers to LLVM for general code | ~70% of GCC/LLVM `-O3` (no heavy loop/SIMD opts) | **Very High** (`gcc -O3` / `clang -O3`, but loses custom alias/borrow info) | Low initially; multi-year effort to approach LLVM |
| **Target Architecture Coverage** | Broadest (x86_64, AArch64, RISC-V, WASM, ARM, embedded) | Good (x86_64, AArch64, s390x, riscv64, WASM) | Inherits LLVM | Limited (amd64, arm64, rv64; mostly Unix) | Broadest (anywhere a C compiler exists) | 1 arch per multi-month effort |
| **Debug Info (DWARF/PDB)** | Mature | Improving (line-tables-only fast; full debug maturing) | Complex across dialects | Minimal | Good via `#line` directives | Heavy engineering effort |
| **SIMD & Intrinsics** | Full target-specific SIMD + auto-vectorization | Good WASM/x86/ARM SIMD | Excellent for vector dialects | No SIMD | Via intrinsics/pragmas or vector extensions | Manual encoding |
| **Build Footprint & RAM** | **Huge** (hundreds of MB–GB; cannot build from source on 4 GiB RAM) | Moderate (Rust library, fast incremental build) | **Huge** (part of LLVM monorepo) | **Tiny** (~14k LoC C99, zero deps, builds in <1s) | **Zero extra deps** (`gcc` 12.2.0 already installed!) | Zero deps; high maintenance |
| **Interoperability with Our MIR** | Direct lowering (MIR → LLVM IR) | Direct lowering (MIR → CLIF) | Extra dialect layer | Simple SSA lowering | Clean readable output for bootstrap debugging | Direct MIR → machine code |
| **Maturity & Risk** | Very mature / low risk | Mature in Wasmtime, maturing for AOT languages | High complexity for general-purpose lang | Small, stable, easy to audit | Very mature for bootstrap | **High risk** if built prematurely |

### Backend Strategy Recommendation: **Pluggable Backend Interface + Staged Execution**

Do **not** build a custom machine-code backend prematurely. Do **not** couple the compiler frontend or MIR directly to LLVM headers or any single backend.

Define a clean, minimal `Backend` trait/interface accepting verified SSA-form **MIR**:

```text
MIR (verified, ownership/borrow/effect-checked, mono/poly tagged)
        │
        ├──► [Stage 1 / Bootstrap — Immediate in this environment]
        │      C99 Backend → gcc -O0 (Dev) / gcc -O3 (Release)
        │      • Zero new deps, works on 2 vCPU / 4 GiB RAM today
        │      • Readable output makes Phase 2–4 semantic/safety debugging trivial
        │      • Native x86_64 binaries + real C ABI interop from day one
        │
        ├──► [Stage 2 / Fast Dev Tier — Once toolchain available]
        │      Cranelift Backend (Debug / Development profiles)
        │      • Sub-second incremental feedback loops without LLVM tax
        │      • Clean Rust/C embedding story
        │
        └──► [Stage 3 / Production Release Tier — Once LLVM prebuilt available]
               LLVM Backend (Release / MaxOpt / SizeOpt profiles, LTO, PGO)
               • Competitive parity or superiority vs. Rust/C/C++ at -O3
               • Full SIMD, cross-compilation, and DWARF debug info
```

**Why NOT MLIR initially?** MLIR shines for tensor/AI compilers and multi-level domain-specific loop transformations (polyhedral tiling, GPU kernel fusion). For a general-purpose systems language, our own typed **HIR** and ownership-aware **MIR** already capture the high-level semantics LLVM cannot see; inserting MLIR between MIR and LLVM adds massive C++ build/memory overhead and complexity without commensurate payoff in v1. (MLIR remains a possible future plugin if GPU/tensor dialects become a goal.)

**Why NOT QBE as primary?** QBE lacks SIMD, Windows/broad target support, and rich DWARF debug info. C99/GCC is *already installed* here, gives stronger release codegen during bootstrapping, and supports full native debugging immediately.

---

## 2. Compiler Implementation Language Evaluation

| Factor | **C++20** (via `g++ 12.2.0`) | **C11** (via `gcc 12.2.0`) | **Rust** (not installed) | **Zig** (not installed) | **TypeScript / Bun** (installed) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Available Right Now?** | **Yes** (`g++ 12.2.0`) | **Yes** (`gcc 12.2.0`) | No | No | Yes (`bun 1.4.5`) |
| **Compiler Runtime Speed** | Excellent | Excellent | Excellent | Excellent | Too slow for production compiler target |
| **Memory Safety of Compiler** | Moderate (arena alloc + ASan/UBSan discipline) | Low | **Excellent** (borrow-checked AST/IR) | Moderate (safety checks in Debug) | High (GC) |
| **Data-Oriented Flat IR** | Excellent | Excellent | Good (index arenas) | Excellent (built-in MultiArrayList) | Poor (GC object churn) |
| **LLVM / Cranelift Integration** | Native C++ APIs (LLVM); C ABI (Cranelift) | Native LLVM-C API | Native Cranelift; `inkwell`/LLVM-C | Good C ABI | Awkward FFI |
| **Build Time (4 GiB RAM host)** | Fast (keep headers lean, use unity/small TUs) | **Very Fast** | Moderate (plus toolchain install) | Fast (plus toolchain install) | Instant |
| **Ecosystem Fit for Bootstrap** | Strong | Strong | Strongest long-term if provisioned | Strong | Prototype lexer/parser only |

### Implementation Language Recommendation

There are two honest engineering options depending on whether you want **immediate zero-install execution in this environment** or are willing to **provision `rustc`/`cargo`**:

- **Option A (Recommended for immediate progress in this workspace): Clean C++20 (LLVM-free subset + arena allocation)** — Builds instantly with the already-installed `g++ 12.2.0`, uses strict `-Wall -Wextra -Werror -fsanitize=address,undefined` in tests, zero external deps, flat arena-allocated IRs (`uint32_t` node indices, never raw pointer graphs), and clean C ABI boundary so Cranelift/LLVM can be plugged in later without rewriting the compiler.
- **Option B (Alternative if toolchain provisioning is approved): Rust** — Stronger memory safety in the compiler itself and direct native embedding of **Cranelift** (`cranelift-codegen`, `cranelift-object`). Downside: `rustc`/`cargo` are not currently installed here, and a 4 GiB RAM container makes large Rust+Cranelift builds heavier.
- **Not Recommended:** Implementing the production compiler in TypeScript/Node/Python (violates compilation-speed objectives) or jumping to self-hosting before the language and memory model stabilize (creates massive bootstrapping drag).

**Decision Requested Before Phase 2:** Confirm Option A (C++20 zero-dep compiler bootstrapping to C99/GCC, later adding Cranelift/LLVM plugins) vs. Option B (installing Rust toolchain and building in Rust with Cranelift from the start).

---

## 3. Optimization Profiles (Target Design)

| Profile | Backend | Opt Level | Safety Checks | Debug Info | Goal |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `debug` | C99 (`-O0`) → Cranelift (later) | None | Full bounds/overflow checks | Full | Fastest rebuild loop, clean stepping |
| `dev` | C99 (`-O1`) → Cranelift (later) | Light | Full bounds/overflow checks | Line tables | Fast rebuilds with usable runtime speed |
| `release` | C99 (`-O3`) → LLVM (`-O3`) | Aggressive | Overflow opt-in / bounds elided when proven | Optional | Production throughput & latency |
| `max` | LLVM (`-O3` + LTO + PGO + target CPU) | Maximum | Same as `release` | Optional | Benchmark peak performance |
| `size` | LLVM (`-Oz` + LTO + strip) | Size | Same as `release` | Stripped | Embedded / CLI / minimal binary footprint |

*Note: Memory safety guarantees (ownership, borrow, lifetime, region, and data-race checks) are **identical** across all optimization profiles. Optimization flags may elide proven-redundant bounds checks, never disable compile-time safety verification.*
