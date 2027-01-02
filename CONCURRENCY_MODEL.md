# Rime Concurrency Model Specification (Phase 1 Draft)

> **Language:** Rime (`0.1.0-stable`)  
> **Status:** Phase 1 Specification — Draft (Implementation begins Phase 6)
>
> **Current implementation note:** concurrency defaults to the pthread runtime
> in the C99 backend. An experimental opt-in scheduler slice is available in
> `compiler/backend/mir_c99_backend.cpp`: `--scheduler=coop` (single-threaded,
> deterministic with `--scheduler-seed=N`) and `--scheduler=workers`
> (`--workers=N`, default 2, range 1..256) using stackful contexts (`ucontext`
> on POSIX, fibers on Windows) and channel/join wait queues. Native x86-64 and
> AArch64 backends remain on pthread; passing `--native` with a custom scheduler
> prints a note and uses the portable C99 scheduler runtime. `async fn`
> and prefix `await` run directly on the current task: `await f(args)` executes
> `f` inline on the caller's stack under the pthread scheduler or on the current
> scheduler task under `--scheduler=coop` and `workers`, and `await task` joins
> an existing `Task`. A non-awaited call to an `async fn` returns a lazy
> `Task<T>` future that does not execute until awaited or joined. Stackless
> state-machine lowering, suspension points beyond blocking runtime operations,
> and the M:N work-stealing scheduler remain future work. In scheduler mode, blocking C99
> file/stdin/socket/TLS operations are isolated through a worker pool; native
> receive buffers use per-thread storage from the companion C runtime
> (`rime --emit-native-runtime`). See `KNOWN_LIMITATIONS.md`.

---

## 1. Core Design Philosophy

1. **Structured Concurrency First:** Every concurrent task belongs to an enclosing lexical **`scope`**. A `scope` never exits until all its child tasks complete or finish cancellation cleanup.
2. **Zero `'static`/`Arc` Tax for Local Parallelism:** Because child tasks cannot outlive their parent `scope`, they can safely borrow parent stack frames (`read` for `Share` types, disjoint `inout` for `Send` types) and parent `region` handles.
3. **Runtime-Optional Lowering:** `async` functions compile to **zero-allocation stackless state machines** independent of the scheduler.
   - **App mode (`std.runtime`):** Lightweight M:N work-stealing scheduler with async I/O event loop (epoll/io_uring/kqueue/IOCP).
   - **System/Embedded mode (`core` only):** Zero-heap state-machine polling; link no scheduler at all.
4. **Static Data-Race Freedom:** Guaranteed by affine `move` (`Send`), shared `read` (`Share`), disjoint `inout`, synchronized cells (`Mutex`, `RwLock`, `Atomic`), and typed channels.

---

## 2. Primitives & Constructs

### 2.1 `async fn` and `await`
- `async fn fetch(url: str) -> Result<String, NetError>` has the `async` effect.
- Calling an `async fn` returns a lazy state-machine future (zero execution until awaited or spawned into a `scope`).
- Postfix `.await` (or prefix `await expr` — see `docs/SYNTAX_PROPOSAL.md`) suspends the current task cooperatively.

### 2.2 Structured `scope` and `spawn`
```rime
let results = scope |s| {
    let a = s.spawn(compute(read shared_cfg, 1))
    let b = s.spawn(compute(read shared_cfg, 2))
    (a.await, b.await)
}
// Guaranteed: both `a` and `b` have finished before this line executes.
// `shared_cfg` is safely borrowed from the stack without Arc or 'static.
```
- **Error / Panic Propagation:** If a child task fails or is cancelled under `try_scope`, sibling tasks automatically receive a cancellation signal and finish clean teardown before the scope returns the error (no leaked/zombie tasks).
- **Task Groups (Dynamic Fan-Out):** `s.spawn_group()` handles dynamically sized concurrent workloads (e.g., spawning per incoming connection or batch item) with optional concurrency limits (`max_tasks`).

### 2.3 Cooperative Cancellation
- Every `scope` owns an atomic cancellation token inherited by child tasks.
- Checked automatically at `.await` suspension points and pollable explicitly inside CPU-bound loops via `ctx.is_cancelled()`.
- Dropping/exiting a scope cancels **and awaits** cleanup of children — eliminating silent cancel-safety corruption of half-completed futures.

### 2.4 Channels & Message Passing
- **`channel<T>(cap)`** — bounded MPMC/SPSC/MPSC zero-copy channel (`T: Send`). Ownership moves into the channel on `send(move val)` and out on `recv()`.
- **Bounded by default** (explicit backpressure prevents unbounded memory growth). Unbounded variant requires explicit opt-in (`unbounded_channel<T>()`).
- **Select (`race`):** Structured multi-wait primitive that cancels losing branches and awaits their cleanup deterministically.

### 2.5 Synchronization & Parallel Primitives
- `Mutex<T>`, `RwLock<T>`, `Once<T>`, `Barrier`, `Semaphore`.
- Lock guards are second-class affine values; releasing happens deterministically at scope exit (or explicit `drop(guard)`).
- Lock guards are **not `Send` across `.await`** unless an explicit async-aware `AsyncMutex<T>` is used (prevents classic thread-starvation deadlocks in M:N schedulers!).
- `Atomic<T>` with explicit memory orderings (`Relaxed`, `Acquire`, `Release`, `AcqRel`, `SeqCst`).
- Data-parallel helpers: `par_for` / `par_map` built cleanly atop `scope` + disjoint slice splitting.

---

## 3. Dual-Mode Execution Guarantee

| Mode | Scheduler | Heap Alloc | Target |
| :--- | :--- | :--- | :--- |
| **Runtime-assisted** | Work-stealing M:N pool (`std.runtime`) | Minimal (per-task slab/arena) | Servers, CLIs, desktop, services |
| **Runtime-free** | Caller-driven state machine / `core.poll` | **Zero** (`@noalloc` compatible) | Embedded MCUs, kernels, drivers, WASM |

---

## 4. Scheduler Architecture (Phase 6 Target)

- **Work-stealing deques** (Chase–Lev) per OS worker thread, pinned optionally for NUMA/locality.
- **Task-local scratch region** attached to each lightweight task for O(1) short-lived allocations during a request/task turn.
- **Blocking isolation:** Explicit `blocking { ... }` offloads synchronous C/OS calls to a dedicated blocking pool so worker threads never stall.
- **Deterministic test scheduler:** Single-threaded seeded pseudo-random interleaving executor (`test.Determinism`) to reproduce concurrency bugs deterministically before running multi-core stress tests.
