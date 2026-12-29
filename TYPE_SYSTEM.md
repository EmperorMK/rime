# Rime Type & Effect System Specification (Phase 1 Draft)

> **Language:** Rime (`0.1.0-stable`)  
> **Status:** Phase 1 Specification — Draft (Implementation begins Phase 3)

---

## 1. Design Principles

1. **Strong, Static, Sound:** No implicit lossy numeric conversions (`i32` does not silently widen to `f64` or narrow to `i16`).
2. **Function-Local Bidirectional Inference:** Infer local bindings, closures, generic call arguments, and intermediate types automatically; **require explicit parameter and return types on `pub fn`** to guarantee modular incremental compilation, clear API contracts, and localized error messages.
3. **Expressive Without Academic Bloat:** Include ADTs, exhaustive pattern matching, traits/interfaces, associated types, and const generics. Defer HKTs, GADTs, and full dependent types beyond v1.
4. **Targeted Effect Tracking:** Track only the 5 effects directly tied to safety, determinism, and systems performance: `mut`, `alloc`, `io`, `async`, `unsafe`.

---

## 2. Type Kinds

### 2.1 Nominal Product Types (`struct`)
```rime
pub struct Vec2 {
    pub x: f32
    pub y: f32
}
```
- Nominal equality (two structs with identical fields are distinct types).
- Default layout: `layout(rime)` — compiler may reorder fields to minimize padding.
- Guaranteed ABI layouts: `#[layout(c)]` (C ABI exact order/alignment), `#[layout(packed)]` (no padding, field access checked/aligned carefully), `#[layout(transparent)]` (single-field newtype with zero wrapper overhead).

### 2.2 Structural Product Types (Tuples)
```rime
let pair: (i32, str) = (42, "ok")
```
- Lightweight anonymous grouping; supports destructuring.

### 2.3 Algebraic Data Types (`enum`)
```rime
pub enum Json {
    Null
    Bool(bool)
    Number(f64)
    Text(String)
    Array(Vec<Json>)
    Object(Map<String, Json>)
}
```
- Tagged unions with deterministic niche optimization (e.g., `Option<NonZeroU64>` has `size_of == 8`, `Option<str>` reuses null pointer).
- Payload variants may be unit, positional tuple, or named-field structs.

### 2.4 Exhaustive Pattern Matching (`match`)
- `match` is an expression (returns a value when arms match a common type).
- Must cover all possible variants/ranges; unreachable arms are compiler warnings (errors under strict lint).
- Supports nested destructuring, guards (`if cond`), or-patterns (`A | B`), and binding capture without implicit cloning (binds by `read` view by default, or `move` when explicitly moved).

### 2.5 Generics, Interfaces (`trait`), Associated Types, Const Generics
```rime
pub trait Hasher {
    type Output
    fn update(inout self, bytes: [u8])
    fn finish(move self) -> Self.Output
}

pub struct RingBuf<T, const N: usize> {
    data: [T?; N]
    head: usize
    len: usize
}
```
- **Monomorphization + Selective Sharing:**
  - In `release`/`max` profiles: monomorphize hot/generic code for zero-cost dispatch.
  - In `debug`/`dev`/`size` profiles: compiler may share instantiations for identical layouts or emit witness-table dispatch on cold generics to slash compile time and binary size (supports the 3–10× Debug RAM & incremental targets).
- **No Turbofish Needed:** Generic type arguments use clean brackets or standard angle brackets parsed unambiguously — Rime uses `[T]` for slices, wait! **Critical parser ambiguity check:** `[T]` for slices vs. `foo[T]` for indexing vs. `<T>` for generics.
  - **Resolution:** Use `<T>` strictly for generic declarations and explicit instantiations, with **type inference eliminating explicit `<T>` at 95%+ of call sites**, and disambiguate `f<T>(x)` via lookahead strictly on type-argument positions (no ambiguous expression-level `a < b > c` when `f<...>(...)` uses a dedicated parser rule or `f::<T>`? Even cleaner: **square brackets for generics?** No, then `Vec[T]` vs. `arr[i]` collides. **Using `.<T>` or `<T>` with explicit `type` context:** `foo<i32>(x)` is unambiguous in type positions and function-call positions followed by `(` when parsed with bounded backtracking in our flat parser!).

### 2.6 Marker Capabilities (Compiler-Built-In Traits)
| Marker | Meaning | Auto-derived? |
| :--- | :--- | :--- |
| `Copy` | Safe to duplicate bitwise; no custom drop | Opt-in (`derive(Copy)`) or implicit for scalars |
| `Send` | Safe to transfer ownership across thread/task boundaries | Auto-derived if all fields are `Send` |
| `Share` | Safe to share immutable `read` references across threads | Auto-derived if all fields are `Share` (e.g., false for `Cell`, non-atomic `Shared<T>`) |
| `Eq` / `Ord` / `Hash` | Value equality, ordering, hashing | `derive(...)` |
| `Drop` | Custom deterministic destructor | Explicit impl only; non-`Copy` |

### 2.7 Function & Closure Types
- Non-capturing function pointer: `fn(i32, i32) -> i32` (C ABI compatible when `extern "C"`).
- Second-class closures (default): may capture local `read`/`inout` bindings from the enclosing frame, **cannot escape** the enclosing frame/call, **zero heap allocation**.
- Owned/escaping closures (`move fn(...) -> ...`): explicitly move captured values in; may be stored in structs or returned if `Send` + non-region-escaping.

---

## 3. Targeted 5-Effect System

| Effect | Triggered By | Why It Exists |
| :--- | :--- | :--- |
| `mut` | Mutating a binding or passing/holding `inout` projection | Enables optimization, constant folding, and pure/read-only guarantees |
| `alloc` | Heap/global allocation or growing a dynamic container | Enforces zero-allocation hot paths, kernels, and interrupt handlers (`@noalloc`) |
| `io` | Filesystem, network, clock, randomness, stdin/stdout | Separates pure logic from side-effecting edges; aids testing & security audit |
| `async` | Suspending execution (`await`, structured task spawning) | Drives stackless state-machine lowering & enforces no-blocking invariants |
| `unsafe` | Raw pointer deref/arith, calling `unsafe fn`, FFI, manual free | Isolates memory-safety trust boundary for audit & security review |

### Effect Rules & Annotation Ergonomics (Anti-Coloring Balance)
- **Within a module:** All 5 effects are **inferred automatically** from function bodies.
- **At `pub fn` boundaries:**
  - **`async` and `unsafe` are mandatory annotations** (because they change calling ABI / safety trust boundary).
  - **`mut`, `alloc`, and `io` are inferred and checked**, with optional explicit **contract ceilings** that callers can rely on and compilers enforce:
    - `@pure` = forbids `mut` (observable), `alloc`, `io`, `async`, `unsafe`.
    - `@noalloc` = forbids `alloc` (guarantees zero dynamic allocation in the entire call graph).
    - `@noio` = forbids `io` (pure compute + local allocation allowed).
    - `@effects(alloc, io)` = explicit allowlist for security-sensitive APIs.
- **Why this avoids "colored function" hell:** Ordinary business/utility functions don't require annotating `mut`/`alloc`/`io` everywhere, yet systems programmers get rock-solid static proofs whenever they write `@noalloc` or `@pure`.
- **Effect Polymorphism for Higher-Order Functions:** Second-class callbacks (e.g., `slice.map(f)`) are automatically effect-polymorphic in the callback's effects without extra syntax.

---

## 4. Bidirectional Local Type Inference Rules (Summary)

1. **Synthesize (`Γ ⊢ e ⇒ T`):** Literals (default `i32`/`f64` if unconstrained), variable lookup, typed constructors, explicit casts (`as`), annotated functions.
2. **Check (`Γ ⊢ e ⇐ T`):** Lambdas inheriting parameter types, `None` inheriting `T?`, integer/float literals narrowing safely to target width with **compile-time range checking**, empty array/vec literals, `match` arms against expected result type.
3. **Provenance Tracking:** Every type variable stores the AST span of its introduction and every unifying constraint. Unification failures report *both* the expected source span and the conflicting source span.
4. **No Silent Generalization:** Local `let` bindings remain monomorphic unless explicitly declared `fn` with generic parameters (prevents accidental exponential inference blowups and keeps compile times predictable).
