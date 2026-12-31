# Rime Language Specification (Phase 1 Draft)

> **Language Name:** **Rime**  
> **File Extension:** `.rime`  
> **Status:** Phase 1 Specification — Complete Draft (Implementation begins Phase 2)  
> **Version:** 0.1.0-stable  
> **Compiler Host:** Zero-dependency C++20 (`g++ 12.2.0` bootstrap)  
> **Note:** Features described here are **specified**, not yet implemented. Implementation status is tracked honestly in `ROADMAP.md`.

---

## 1. Mission, Goals, and Non-Goals

### 1.1 Primary Goals
1. **Static Memory & Concurrency Safety Without GC:** Prevent use-after-free, double-free, dangling references, invalid accesses, and data races at compile time with zero mandatory tracing garbage collector.
2. **Low-Friction Everyday Ergonomics:** Eliminate Rust-style lifetime annotation walls (`'a`) in ordinary code via Mutable Value Semantics (MVS), second-class projections, and scoped regions.
3. **Measurable Compile-Time & Resource Targets (Workable Targets):**
   - **~10× faster incremental rebuilds** than comparable Rust workflows (function-granularity query caching, flat `uint32_t`-indexed arena IR, no token-stream proc-macros, non-LLVM Debug/Dev backend).
   - **3–10× lower peak compiler RAM in Debug/Dev builds** (zero-copy lexing, flat arena IR, no LLVM heap in Debug, avoiding eager full monomorphization in Debug).
   - **Workload-specific runtime advantages** (10×+ where scoped arena/region allocation, layout control, or contention elimination replace per-object heap churn), while targeting **parity or better vs. Rust/C/C++ at `-O3`** once LLVM lands.
4. **Native Performance & Explicit Control:** Predictable layouts, explicit allocator/region handles, explicit SIMD, zero hidden heap allocations, deterministic resource destruction.
5. **Runtime-Optional Structured Concurrency:** Same language semantics for full work-stealing server apps and zero-heap embedded/kernel targets.
6. **Clean C ABI Interoperability:** Direct `extern "C"` linkage and predictable `#[layout(c)]` structs.

### 1.2 Explicit Non-Goals (v1)
- **Not** targeting a blanket 10× runtime speedup over Rust/C `-O3` on identical scalar algorithms.
- **Not** targeting 10× faster cold Release (`-O3`/LTO) builds when using LLVM.
- **Not** providing a mandatory tracing garbage collector.
- **Not** implementing full bidirectional C++ template/overload ingestion in v1 (C ABI first; C++ bridge deferred post-1.0).
- **Not** implementing higher-kinded types (HKTs), full dependent types, or multi-shot algebraic effect handlers in v1.
- **Not** implementing token-stream procedural macros (`syn`/`quote` style). Typed sandboxed `comptime` replaces them.
- **Not** self-hosting before the memory model and type system stabilize.

---

## 2. Core Values & Primitive Types

| Category | Types | Semantics |
| :--- | :--- | :--- |
| Signed Integers | `i8`, `i16`, `i32`, `i64`, `i128`, `isize` | Two's complement; exact width. |
| Unsigned Integers | `u8`, `u16`, `u32`, `u64`, `u128`, `usize` | Exact width; `usize` matches pointer width. |
| Floating Point | `f32`, `f64` | IEEE-754 binary32 / binary64. |
| Boolean | `bool` | 1 byte (`true` / `false`). |
| Character | `char` | 4-byte Unicode scalar value (`U+0000..=U+10FFFF`, excluding surrogates). |
| Unit / Never | `()`, `never` | Zero-sized empty tuple / uninhabited diverging type. |
| Text / Slices | `str`, `[T]`, `[T; N]` | UTF-8 immutable view (`str` = ptr+len), contiguous slice view (`[T]` = ptr+len), fixed inline array `[T; N]`. |
| Raw Pointers | `*T`, `*mut T` | **Dereference/arithmetic allowed only inside `unsafe`.** |

### Integer Overflow Policy (Resolved for v1)
- Standard arithmetic (`+`, `-`, `*`) **traps (aborts/panics safely)** on overflow in `debug` and `dev`, and **wraps cleanly in two's complement** in `release`/`max`/`size` — **no undefined behavior in any profile.**
- Explicit intent intrinsics are always available in all profiles: `wrap_add`/`wrap_sub`/`wrap_mul`, `sat_add`/`sat_sub`/`sat_mul`, and `checked_add`/`checked_sub`/`checked_mul -> T?`.

### Nullability
- **Non-null by default.** Nullable values use `T?`, sugar for the niche-optimized `Option<T>` enum (`Some(T) | None`). References, non-zero handles, and `NonNull<T>` have zero size overhead when wrapped in `T?`.

---

## 3. Bindings, Mutability, and Functions

- **`let x = expr`** — immutable binding (type inferred; cannot reassign or take `inout` projection).
- **`var x = expr`** — mutable binding (can reassign and project `inout`).
- **`const X = expr`** — compile-time constant (evaluated in sandboxed `comptime`; zero runtime storage if inlined).
- **Parameter Passing Modes:**
  - `read` (default for non-`Copy` types; bitwise value copy for small `Copy` types) — immutable non-storable view.
  - `inout` — exclusive mutable non-storable projection (caller passes with explicit `inout` or `&mut`? Rime uses explicit **`inout`** at call sites too for aliasing visibility, e.g. `push(inout items, val)` — see `docs/SYNTAX_PROPOSAL.md`).
  - `move` — transfers affine ownership into the callee (`consume` semantics); caller cannot use the binding afterward.

---

## 4. Error Handling

Rime separates **recoverable errors** from **unrecoverable invariant bugs**:

1. **Recoverable Errors:** Explicit sum type `Result<T, E>` (`Ok(T) | Err(E)`).
   - Concise postfix propagation operator **`!`**? No — `!` clashes with boolean negation visually. Rime uses postfix **`?`** for propagating both `T?` (`None`) and `Result<T, E>` (`Err(e)`) out of functions returning compatible `T?` / `Result<U, E>`.
   - Rich error conversion via `From<E1, E2>` interface (explicit or automatic via `?`).
   - Exhaustive `match` when handling errors inline, plus `or return` / `or else` sugar (see `docs/SYNTAX_PROPOSAL.md`).
2. **Unrecoverable Bugs / Contract Violations:** `panic("msg")` unwinds? **Default: abort with deterministic backtrace/message** (zero DWARF unwinding table bloat, predictable binary size, safe across FFI and embedded). Optional test-harness catch for unit tests only.

---

## 5. Module System & Visibility

- **1 file = 1 module.** No header files, no forward declarations required for top-level items within a module/package.
- **Directory = namespace.** `net/http.rime` maps to module `net.http`.
- **Visibility:** Private to module by default; **`pub`** exports to parent/external modules; **`pub(pkg)`** exports strictly within the package.
- **Imports:** Explicit `use std.io` or `use net.http.{Request, Response}`. No wildcard glob imports in library public APIs (`use foo.*` warns in linter).
- **Initialization Order:** No hidden pre-`main` global constructors. Module-level `const` values are purely compile-time; mutable global state requires explicit synchronization primitives (`Atomic*`, `Once<T>`, `Mutex<T>`) and is audited.
- **Package Cycles:** Package dependency graph must be a strict DAG (enables parallel, incremental compilation).

### 5.1 Implementation Notes (Phase 8)

Implemented in `compiler/semantic/modules.{hpp,cpp}` and wired into `rime run/build/check`, `rime lint`, and `rime test`:

- Syntax: `use a.b.c` (imports every `pub` item of module `a.b.c`) and `use a.b.c.{X, Y}` (imports only the named `pub` items). Function calls may also be module-qualified: `a.b.c.fn(...)`. Two modules may export the same name; importing both unqualified is rejected with `E0605` until the call is qualified.
- Resolution: for an importing file in directory `D`, the compiler searches `D`, each parent directory of `D`, and the current working directory for `<seg1>/<seg2>/.../<last>.rime` and then `<dir>/stdlib/<seg1>/.../<last>.rime`. The first match wins, so local modules shadow the standard library.
- Standard library root: `stdlib/core/`, `stdlib/alloc/`, `stdlib/std/` (see `stdlib/README.md` for the modules implemented so far).
- `pub` items are exported; non-`pub` items of a module are not visible to importers. `impl` blocks, `extern "C"` declarations, and `@c_include` directives from an imported module are always included.
- Diagnostics: `E0600` unreadable source/module, `E0601` module not found, `E0602` module failed to compile, `E0603` requested public item does not exist, `E0605` ambiguous unqualified import (qualify with a module path).
- Module scope: functions, constants, structs, and enums are registered per module with module-suffixed C symbols. A module's own items resolve in its own scope first; `pub`/`pub(pkg)` imports resolve from the importing module's selected names. Struct and enum annotations import types by name; functions can also be called with a qualified module path.

---

## 5.2 C ABI Interoperability (Phase 8)

- **Direct declaration:** `extern "C" fn puts(s: str) -> i32` declares an external C function with no body.
- **C header include:** `@c_include("math.h")` emits `#include <math.h>` in the generated C.
- **String ABI:** a `str` argument to an `extern "C"` function is passed as a NUL-terminated `const char*` (its `.ptr` field); all other scalar types use the C99 types in `TypeInfo::c_name` (`i32`→`int32_t`, `f64`→`double`, etc.).
- **Linker flags:** `rime build/run ... --link <lib>` appends `-l<lib>`; `--cc <compiler>` (or `CC` env) selects the C compiler and the portable C99 backend (unless `--native` is given).
- **Libraries:** `rime build file.rime --lib -o libfoo.a` builds a static archive (via `cc -c` + `ar rcs`), `--shared` builds a shared library (`-fPIC -shared`). In library mode `pub` functions keep external linkage and the C `main` wrapper is omitted.
- **Header generation:** `rime --emit-h file.rime -o foo.h` writes a C header with `rime_str` and prototypes of all `pub` functions (`rm_fn_<name>`).
- Diagnostics: `E0142` missing ABI string / `fn`, `E0143` unsupported ABI, `E0144` extern function with a body, `E0207` generic extern function.

---

## 6. Compile-Time Execution (`comptime`)

Rime replaces token-stream procedural macros with **typed, deterministic, sandboxed `comptime` evaluation** running directly on Rime's typed HIR:

- `comptime fn foo(...) -> T` — executes at compile time when given constant arguments, or generates specialized types/tables.
- `comptime { ... }` — evaluates a block at compile time and embeds the resulting constant value/layout.
- **Strict Sandbox Rules:**
  - **Allowed:** Arithmetic, structs/enums/arrays, loops, bounded comptime heap allocation (freed or frozen into read-only data), type introspection (`@size_of(T)`, `@align_of(T)`, `@fields(T)`), target queries (`@target_arch()`).
  - **Forbidden:** Filesystem/network/env I/O, randomness, system clock, FFI, `unsafe` pointer casts, unbounded recursion/steps (configurable step & memory caps for reproducible builds and security).

---

## 7. Optimization Profiles (Semantic Guarantee)

| Profile | Backend (Target) | Bounds / Overflow Checks | Guarantee |
| :--- | :--- | :--- | :--- |
| `debug` | C99 `-O0` → Cranelift | On | Full safety + fast incremental rebuilds |
| `dev` | C99 `-O1` → Cranelift | On | Fast iteration + usable speed |
| `release` | C99 `-O3` → LLVM `-O3` | Overflow wraps; proven-safe bounds elided | Production speed; zero UB |
| `max` | LLVM `-O3` + LTO + PGO | Same as `release` | Peak benchmark performance |
| `size` | LLVM `-Oz` + LTO + strip | Same as `release` | Minimal binary size |

Compile-time ownership, borrow, region, effect, and data-race safety rules are **identical in every profile**.

---

## 8. Unresolved Questions Carried Into Phase 2–4 Validation

1. Exact ergonomics of **yielding sub-projections** (`get` views returning slices/refs into a container without `'a`) — benchmark both `view fn` (caller-scoped single-source projection) and subscript `yield` syntax on real collection code in Phase 1 examples & Phase 4 tests.
2. Whether `inout` at call sites feels pleasantly explicit or overly verbose in deeply chained method calls (e.g., `list.push(x)` auto-borrowing `self` as `inout` for mutating methods vs. free functions requiring `inout`).
3. Optimal default threshold for small-type bitwise `Copy` vs. `read` indirection in the C ABI and internal ABI.
4. Public effect annotation defaults: inferred-everywhere with opt-in `@pure`/`@noalloc`/`@noio` contracts vs. mandatory `io`/`async`/`unsafe` on `pub fn`. (Current draft recommends **explicit `async` & `unsafe` on `pub fn`; `mut`/`alloc`/`io` inferred internally and opt-in/checked via contracts** — to be tested in examples.)
5. Standard error type ergonomics for multi-error application functions (`enum Error` vs. lightweight structural error unions in v2).
