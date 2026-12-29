# Technical Risks & Unresolved Research Questions (Phase 0)

> Status: **Phase 0 Complete — Living Risk Register**  
> Date: 2026-12-21  
> Policy: Track genuine engineering risks honestly with concrete mitigations and kill/pivot criteria. Update as phases progress.

---

## 1. High-Severity Technical Risks

### R1: Soundness Bugs in Ownership, Borrow, and Region Inference
- **Risk:** Combining Mutable Value Semantics (MVS), flow-sensitive borrow inference, and scoped regions creates subtle interactions (e.g., partial moves inside loops, region handles stored in containers escaping via closures/coroutines, aliasing through `inout` projections across re-entrant calls). One soundness bug invalidates the language's entire premise.
- **Likelihood:** High (universal risk for safe systems languages).
- **Impact:** Critical.
- **Mitigation:**
  1. Write a minimal formal core calculus (syntax, typing, ownership/region rules, soundness argument) in `spec/` before Phase 4 implementation.
  2. Enforce a strict **law of exclusivity** on `inout` projections (mirroring Swift/Hylo).
  3. Build an adversarial negative test suite covering use-after-free, double-free, iterator invalidation, region escape, closure capture, self-move, and async-suspension-across-borrows.
  4. Never silence a borrow/region error to make an example compile.
- **Pivot Trigger:** If region inference proves undecidable or produces incomprehensible errors in practice, require explicit lexical `region` annotations at boundaries rather than weakening soundness.

### R2: Ergonomics Wall for Complex Data Structures (Graphs, Doubly-Linked Lists, UI Trees)
- **Risk:** Even with MVS + regions, cyclic/aliased structures can feel awkward if the region handle API is clunky or if developers hit unexpected projection errors when they try to store references in structs.
- **Likelihood:** Medium-High.
- **Impact:** High (fails the "less cognitive overhead than Rust" goal).
- **Mitigation:**
  1. Test competing designs on real examples in Phase 1 (DOM/UI tree, LRU cache, compiler AST, graph BFS/DFS, concurrent work queue) **before** locking syntax.
  2. Provide first-class arena/region handles and a standard `Pool<T>` generational slot-map with clean indexing ergonomics.
  3. Document clear mental models comparing when to use: value, `inout` projection, `region` handle, `Pool<T>`, or `Shared<T>`.

### R3: Monomorphization Bloat vs. Runtime Performance
- **Risk:** Full monomorphization delivers maximum runtime speed (Rust/C++) but wrecks compile time and binary size. Full type erasure/boxing ruins runtime speed.
- **Likelihood:** Medium.
- **Impact:** High (directly impacts compile speed & binary size targets).
- **Mitigation:**
  1. Measure both cold compile time and binary size once Phase 5 lands.
  2. Design MIR to support **mixed dispatch**: monomorphize hot/small generics and Release builds, while permitting dictionary/polymorphic sharing in Debug or size-optimized builds (or for cold code paths, Swift-style witness tables).
  3. Deduplicate identical machine-code instantiations (pointer-type/layout-equivalent monomorphizations).

### R4: Compiler Diagnostics Degradation Under Heavy Inference
- **Risk:** Inferring types, ownership modes, borrows, regions, and effects simultaneously can cause confusing errors far removed from the mistake.
- **Likelihood:** High.
- **Impact:** High (erodes developer productivity advantage).
- **Mitigation:**
  1. Keep inference **function-local** (explicit public function signatures for types; infer ownership/region defaults with clear, printable desugarings).
  2. Attach immutable provenance spans to every inferred constraint and IR node from Phase 2 onward.
  3. Treat diagnostic quality as a tested compiler deliverable (snapshot tests on error messages).

### R5: Concurrency Runtime & State-Machine Complexity
- **Risk:** Lowering `async` functions into stackless state machines while supporting structured concurrency, safe borrowed stack captures, cancellation, and dual-mode (runtime-assisted vs. runtime-free) execution is notoriously intricate.
- **Likelihood:** Medium-High.
- **Impact:** High.
- **Mitigation:**
  1. Defer full work-stealing scheduling to Phase 6; lock down core single-threaded synchronous safety in Phases 2–4 first.
  2. Reuse the exact same MIR borrow/region checker for `async` suspension points (a suspension point is modeled as a liveness barrier; references live across `.await` must reside inside the frame state machine and cannot dangle).
  3. Start with a deterministic single-threaded executor for exhaustive concurrency tests before enabling multi-threaded work stealing.

### R6: Environment & Benchmarking Validity Risk
- **Risk:** This workspace runs inside gVisor (`4.19.0-gvisor`, 2 vCPUs, 4.0 GiB RAM) and lacks `rustc`, `zig`, `go`, `clang`, and `llvm`. Benchmarking against Rust/C/Zig inside gVisor or without those toolchains is impossible or statistically misleading.
- **Likelihood:** Certain (observed in Phase 0).
- **Impact:** High (threatens honest Phase 9 evaluation).
- **Mitigation:**
  1. Explicitly log host specs and gVisor caveats on every run.
  2. Never publish simulated or extrapolated comparison numbers against Rust/Zig.
  3. Separate local correctness/unit testing from external bare-metal CI benchmark runners once Phase 5 produces native executables.

### R7: Scope Creep ("Designing Everything Before Compiling Anything")
- **Risk:** Attempting to implement effects, comptime, async, LSP, package manager, LLVM, Cranelift, and full stdlib simultaneously stalls the project in endless scaffolding.
- **Likelihood:** High (most ambitious language projects fail here).
- **Impact:** Critical.
- **Mitigation:** Strict sequential phase gates. Do not start Phase N+1 until Phase N's runnable tests and acceptance criteria pass.

---

## 2. Unresolved Research Questions (To Resolve in Phase 1)

1. **Exact Calling-Convention Defaults:** Should function parameters default to `read` (immutable borrow) for non-trivial types and bitwise copy for small scalar types (`<= 16 bytes`), or strictly uniform semantic rules with ABI lowering hidden?
2. **Projection Escaping & Returning Values:** In pure MVS (Hylo), returning a projection uses subscripts (`yield`). How readable is subscript syntax for everyday systems programmers returning slices/views (`map.get(k)`, `vec[i]`, string slices)? Compare subscript/yield semantics vs. constrained return-borrow inference.
3. **Region Parameter Ergonomics:** When allocating inside a caller-supplied region, should regions be explicit parameters, implicit capability parameters (effect-polymorphic), or inferred from the destination?
4. **Effect Annotation Policy:** Should `io`, `alloc`, and `async` be inferred inside modules and *optionally* constrained at API boundaries, or *mandatory* on all public function signatures? (Risk: mandatory annotations create "function coloring"; fully invisible effects hurt auditing.)
5. **Integer Overflow Semantics:** Trap/panic in `debug`/`dev` and wrap in `release` (Rust style), trap everywhere with explicit `wrapping_*` ops (strict safety), or opt-in per operation?
6. **Error Handling Mechanism:** Sum types (`Result<T, E>`) with lightweight propagation operator (like `?` / `try`), vs. Zig-style inferred error sets (`!T`), vs. typed checked exceptions lowered to return values?
7. **Nullability:** Strictly algebraic `Option<T>` with niche layout optimization (zero overhead for pointers/references) and concise sugar (`T?`)?
8. **Compile-Time Evaluation Sandbox:** What deterministic subset of the language runs at compile time (heap allocation inside comptime, recursion/step limits, deterministic float math, cross-compilation target layout queries)?
9. **C++ Interop Boundary:** Given Carbon's heavy multi-year Clang investment, should v1 strictly guarantee **full C ABI + automated C header import** and defer C++ class/template interop to a dedicated post-1.0 bridge?
10. **Compiler Implementation Language Approval:** C++20 zero-dep bootstrap (immediate on this host) vs. provisioning Rust + Cranelift.
