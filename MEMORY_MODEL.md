# Rime Memory Model & Formal Safety Rules (Phase 1 Draft)

> **Language:** Rime (`0.1.0-stable`)  
> **Status:** Phase 1 Specification — Complete Draft (Implementation begins Phase 4)  
> **Core Guarantee:** Compile-time memory safety and data-race freedom in safe Rime, with **zero mandatory garbage collector** and **zero silent per-dereference runtime checks**.

---

## 1. Architecture Overview (4-Layer Zero-GC Model)

| Layer | Mechanism | Runtime Cost | Everyday Friction | Primary Use Case |
| :--- | :--- | :--- | :--- | :--- |
| **1. Default** | Affine ownership + **Mutable Value Semantics (MVS)** with second-class non-storable projections (`read`, `inout`, `move`) | **Zero** | **Very Low** (no `'a` annotations) | 90% of application & systems code |
| **2. Regions** | First-class lexical/dynamic **scoped regions (`region`)** with non-escaping region handles (`Ref<r, T>`) | **O(1) bump alloc & bulk free** | Low | ASTs, parsers, per-request data, cyclic graphs |
| **3. Opt-in Shared** | `Shared<T>`, `AtomicShared<T>` (Perceus-style drop/reuse opts), `Pool<T>` (generational slot-map) | Explicit RC or generation check | Low | Cross-lifetime DAGs, dynamic graphs with individual delete |
| **4. Escape Hatch** | `unsafe { ... }` blocks + `*T` / `*mut T` + `unsafe` effect | Zero (programmer-verified) | Explicit & auditable | Allocator internals, intrusive lists, lock-free code, FFI |

---

## 2. Rules for All 14 Required Memory Operations (§5)

### 2.1 Ownership Transfer (`move`)
- Every non-`Copy` value has **exactly one owner** at any program point.
- Assigning `let b = a` or passing `move a` **moves** ownership to `b`/callee. Source `a` becomes statically *uninitialized* (use-after-move is a compile-time error).
- Reassigning a moved `var a = new_val` re-initializes `a`.
- Partial field moves (`let name = user.name`) mark only `user.name` uninitialized; unaffected sibling fields remain readable, and `drop(user)` drops only still-initialized fields (zero double-free).
- Move inside a loop requires either re-initializing on every path back to the loop header or static proof the loop exits after the move.

### 2.2 Immutable References (`read`)
- Parameters and local borrows default to **`read`** projections.
- Multiple simultaneous `read` projections to the same root place are allowed.
- While any `read` projection is live, **no `inout` mutation or `move` of the root (or any overlapping sub-place) is allowed.**
- **Second-class rule:** A `read` projection cannot be stored inside a `struct`, `enum`, or escaping closure. (For storing references across fields, use a `region` handle, `Pool<T>` handle, or `Shared<T>`.)

### 2.3 Mutable References (`inout`)
- Grants **exclusive** read/write access to a place for the duration of the call/projection (**Law of Exclusivity**).
- While an `inout` projection is active, **zero other `read`, `inout`, or `move` accesses** may overlap the same root place (disjoint struct fields like `pair.a` and `pair.b` are allowed simultaneously via field-path splitting!).
- **Second-class rule:** Cannot be stored inside arbitrary structs or escape its enclosing scope.
- **No hidden aliasing:** The compiler statically guarantees two `inout` parameters passed to the same function cannot alias (unless disjoint fields), unlocking C-`restrict`-grade alias optimizations automatically.

### 2.4 Shared Ownership (`Shared<T>`, `AtomicShared<T>`)
- Explicitly constructed opt-in smart handles using deterministic reference counting (zero tracing GC).
- `Shared<T>` is **not `Send` and not `Share`** (non-atomic RC, fast single-threaded updates).
- `AtomicShared<T>` is `Send + Share` when `T: Send + Share` (atomic RC).
- **Perceus-inspired optimization:** When a `Shared<T>` value is uniquely owned at runtime (RC == 1) during a consuming transformation, the compiler may emit reuse-in-place code to avoid allocating.
- **Weak handles (`Weak<T>`):** Explicit cycle-breaking references that upgrade to `T?`.

### 2.5 Mutable Shared State
- **Single-threaded interior mutability:** `Cell<T>` (copy/replace without projecting references out) and `RefCell<T>` (runtime-checked dynamic exclusivity; panics on conflict). Neither is `Share`.
- **Multi-threaded shared mutability:** `Mutex<T>`, `RwLock<T>`, `Atomic<T>` (memory ordering explicit: `Relaxed`, `Acquire`, `Release`, `AcqRel`, `SeqCst`), and typed channels (`Channel<T>`).
- Safe Rime **never** exposes unsynchronized mutable global variables.

### 2.6 Resource Destruction (Deterministic LIFO Drop)
- Owned values run `Drop.drop(inout self)` deterministically at the end of their lexical scope (or immediately on reassignment/last-use early drop? **Policy:** **Lexical-scope LIFO drop** for types with observable `Drop` side effects; compiler may release pure memory *early* after last use via non-lexical liveness when unobservable, preserving predictable lock/file close order!).
- Region-allocated values with trivial/no `Drop` are freed in **O(1)** when the region exits. Values with custom `Drop` registered inside a region are tracked on a compact region drop-list and dropped in LIFO order before memory release.

### 2.7 Reference Validity (No Dangling Pointers)
Three mechanisms enforce validity without `'a` lifetime sigils:
1. **Second-class non-storable projections** cannot outlive their caller/frame.
2. **Controlled `view` projection returns:** A function returning a sub-view of a single input container uses `view fn get(read self, key: K) -> V?` — the returned projection is lexically tied to the *caller's* `self` argument and verified by the compiler's local borrow checker (non-lexical lifetime extent, Polonius-precision CFG liveness). It cannot be returned past `self`'s scope or mutated across live use.
3. **Scoped Region handles (`Ref<r, T>`):** Statically tagged with generative region ID `r`; the type system forbids returning or storing `Ref<r, T>` into any outer region `r' > r`.

### 2.8 Cyclic Data Structures
Safe Rime provides **two zero-UB patterns**:
1. **Scoped `region` arena graphs:** Nodes live in `region r` and link via `Ref<r, Node>` (or `Ref<r, Node>?`). Cycles are completely legal, fast (cache-local bump alloc), and bulk-freed in O(1) when `region r` exits.
2. **Dynamic `Pool<T>` generational slot-map (stdlib):** Returns `Handle<T>` (`u32 index + u32 gen`). Supports arbitrary cyclic insertion and O(1) individual deletion with explicit runtime generation checking on `pool.get(h) -> T?` (no silent overhead on ordinary references).

### 2.9 Memory Allocation
- Every dynamic allocation flows through an explicit **region** or **`Allocator`** interface (`alloc` effect).
- Stack allocation is the default for all fixed-size locals that do not escape.
- Built-in allocator primitives: `SystemAlloc`, `ArenaAlloc` (bump), `PoolAlloc` (fixed slab), `StackBuf<N>` (inline stack backing, `@noalloc`).
- Fallible allocation (`try_alloc -> Result<..., AllocError>`) is first-class for kernels/OOM-safe software.

### 2.10 Memory Deallocation
- Safe code never calls `free()` manually. Memory is released deterministically via affine `Drop` or bulk `region` teardown.
- Manual `dealloc` lives exclusively inside `Allocator` implementations marked `unsafe`.

### 2.11 Pointer Arithmetic
- Raw pointers (`*T`, `*mut T`) may be passed around as opaque values safely, but **dereferencing, offsetting (`ptr.add(n)`), casting to references, or reading uninitialized memory requires `unsafe { ... }`.**
- Typed slice indexing (`slice[i]`) is bounds-checked in safe code (and elided when range/loop analysis proves `i < slice.len`).

### 2.12 Unsafe Memory Operations
- Confined to `unsafe { ... }` blocks and `unsafe fn`.
- Propagates the `unsafe` effect so safety audits can list every `unsafe` boundary in a dependency tree automatically.
- `unsafe` does **not** disable type checking, ownership checking, or borrow checking for safe variables inside the block — it unlocks only the explicit unsafe operations (raw ptr deref, `unsafe fn` call, FFI, transmute, union field access).

### 2.13 References Crossing Asynchronous Suspension Points
- An `async` function compiles to a stackless state machine whose fields store every local live across an `await`.
- **Rule:**
  - `read`/`inout` projections to parameters *borrowed from the caller* are valid across `await` **because** the caller must await/drop the state machine before resuming access (structured exclusivity).
  - Internal self-references to *another local variable inside the same `async` frame* are **rejected** in v1 (prevents invalidation when the state-machine struct moves in memory), or must live inside a task-local `region` or index handle.
  - Because `scope { ... }` joins all child tasks before exit, child tasks may safely borrow parent stack and `region` memory across `await` without `'static` or `Arc`.

### 2.14 Thread Ownership
- Crossing a thread/spawn boundary requires:
  - **`move` values:** `T: Send`.
  - **Shared immutable `read` projections (inside structured `scope`):** `T: Share`.
  - **Shared exclusive `inout` projections (inside structured `scope`):** Disjoint places only, `T: Send`.
- Non-atomic `Shared<T>`, `Cell<T>`, and `RefCell<T>` lack `Send`/`Share`, making unsynchronized cross-thread data races a **compile-time error**.

---

## 3. Minimal Formal Core Calculus (Phase 1 Soundness Blueprint)

Let places $p ::= x \mid p.f \mid *r$ (where $r$ is a region handle), modes $m ::= \text{move} \mid \text{read} \mid \text{inout}$, and region contexts $\mathcal{R}$ be a lexical stack of generative region tokens $r_0 \prec r_1 \prec \dots \prec r_k$ ($r_0$ = `'static`/global, inner scopes pushed right).

Ownership state map $\Delta : \text{Place} \to \{\text{Live}(T), \text{Moved}, \text{Read}(n, \ell), \text{Mut}(\ell), \text{Dropped}\}$.

### Core Typing & Exclusivity Judgments

1. **Affine Move (`MOVE`):**
   $$\frac{\Delta(p) = \text{Live}(T) \quad T \notin \text{Copy}}{\Delta \vdash \text{move}\ p : T \dashv \Delta[p \mapsto \text{Moved}]}$$

2. **Shared Read Projection (`READ`):**
   $$\frac{\Delta(p) \in \{\text{Live}(T), \text{Read}(n, \ell)\} \quad \text{no ancestor/descendant } q \text{ has } \text{Mut}}{\Delta \vdash \text{read}\ p : \text{View}\langle T \rangle \dashv \Delta[p \mapsto \text{Read}(n+1, \ell)]}$$

3. **Exclusive Inout Projection (`INOUT` — Law of Exclusivity):**
   $$\frac{\Delta(p) = \text{Live}(T) \quad \forall q \text{ overlapping } p.\ \Delta(q) = \text{Live}(\_)}{\Delta \vdash \text{inout}\ p : \text{MutView}\langle T \rangle \dashv \Delta[p \mapsto \text{Mut}(\ell)]}$$

4. **Second-Class Non-Escape (`NO-STORE`):**
   $$\text{If } T = \text{View}\langle U \rangle \text{ or } \text{MutView}\langle U \rangle,\text{ then } T \text{ cannot instantiate struct/enum fields or escaping closures.}$$

5. **Region Allocation & Non-Escape (`REGION`):**
   $$\frac{\mathcal{R}, r_{\text{new}} \prec \mathcal{R} \vdash e : U \quad r_{\text{new}} \notin \text{FreeRegions}(U) \quad r_{\text{new}} \notin \text{EscapingStores}(e)}{\mathcal{R} \vdash \text{region}\ r_{\text{new}}\ \{ e \} : U}$$
   - Inside `region r`, allocating `T` produces `Ref<r, T>`. Reading/writing `Ref<r, T>` requires $r \in \mathcal{R}$ and obeys the same dynamic/static alias check (within one thread, `Ref<r, T>` allows cyclic links with `read`/`inout` checked per root access via region-scoped borrowing).
   - At region exit, $r_{\text{new}}$ is popped; because $r_{\text{new}} \notin \text{FreeRegions}(U)$, **no handle to $r_{\text{new}}$ can exist after teardown.**

6. **Structured Task Capture (`SCOPE-SPAWN`):**
   $$\frac{\text{task spawned in } \text{scope}_s \quad \forall \text{captured } \text{read}\ p.\ p \text{ lives } \ge \text{scope}_s \land T_p : \text{Share} \quad \forall \text{captured } \text{move}\ v.\ T_v : \text{Send}}{\text{safe under join-before-exit of } \text{scope}_s}$$

### Key Soundness Invariant
> **Theorem (Target Proof Obligation for Phase 4):** For any well-typed program containing zero `unsafe` blocks, evaluation never produces: (a) access to a `Moved`/`Dropped` place, (b) concurrent overlapping `Mut` and `Read`/`Mut` accesses on the same memory location, (c) a live `Ref<r, T>` after `region r` exits, or (d) a data race across tasks.

*Honest note:* This blueprint is not yet machine-checked (unlike RustBelt in Coq/Iris). Phase 4 requires an exhaustive adversarial negative test suite validating every rule above, especially partial moves, field splitting, loop moves, and region escape via generics/closures.
