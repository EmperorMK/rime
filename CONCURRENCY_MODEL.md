# Rime Concurrency Model Specification (Phase 1 Draft)

> **Language:** Rime (`0.1.0-stable`)  
> **Status:** Phase 1 Specification — Draft (Implementation begins Phase 6)
>
> **Current implementation note:** concurrency defaults to the pthread runtime.
> The shared cooperative/worker scheduler core lives in
> `compiler/backend/scheduler_runtime.hpp` and is emitted by both the C99 and
> native runtimes: `--scheduler=coop` (single-threaded, deterministic with
> `--scheduler-seed=N`) and `--scheduler=workers` (`--workers=N`, default 2,
> range 1..256) use stackful contexts (`ucontext` on POSIX, fibers on Windows),
> ready/wait queues, join waiters, and channel blocking. Native x86-64 and
> AArch64 backends use the shared scheduler core for task/scope/channel
> operations. Blocking file/stdin/socket/TLS operations are still isolated
> through the C99 worker pool; on native backends a custom scheduler that uses
> blocking I/O falls back to the C99 runtime until native blocking adapters are
> implemented. `async fn` and prefix `await` run directly on the current task:
> `await f(args)` executes `f` inline on the caller's stack under the pthread
> scheduler or on the current scheduler task under `--scheduler=coop` and
> `workers`, and `await task` joins an existing `Task`. A non-awaited call to an
> `async fn` returns a lazy `Task<T>` future that does not execute until awaited
> or joined. Stackless state-machine lowering, suspension points beyond blocking
> runtime operations, and the M:N work-stealing scheduler remain future work.
> Native receive buffers use per-thread storage from the companion C runtime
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

---

## 5. Runtime ABI Contract (MVP-0)

This section records the contract that generated code and the runtime must share while the native scheduler milestone is in progress. It is a description of the current implementation and the target invariants, not a user-visible language interface.

### 5.1 Scheduling model

- **Modes:** `pthread` (one OS thread per spawned task), `coop` (single-threaded, seeded ready queue), and `workers` (bounded worker pool; default 2 workers, range 1..256).
- **C99 scheduler task states:** `READY`, `RUNNING`, `WAIT_SEND`, `WAIT_RECV`, `WAIT_JOIN`, `WAIT_BLOCKING`, and `DONE`.
- **Ready queue:** intrusive FIFO with optional seeded front insertion.
- **Wait queues:** intrusive task queues for channel senders/receivers and join waiters.
- **Thread-local state:** the current task, the task entry pointer, and the current worker context are thread-local in the runtime.
- **Lazy futures:** a deferred task stores its callable and argument but is not started; `join` starts it, while scope teardown frees an unstarted lazy task without executing it.
- **Cancellation:** `rime_scope_cancel` sets an atomic flag and `rime_scope_is_cancelled` reads it. This is cooperative: it does not forcibly interrupt a blocked operation.

### 5.2 Blocking-operation contract

In scheduler mode, a task performing file, stdin, TCP, UDP, or TLS work dispatches it through the blocking pool:

1. The operation is queued as a blocking job.
2. The task state becomes `WAIT_BLOCKING` and the task suspends.
3. A blocking worker executes the operation, preserving/migrating task-local I/O buffers.
4. Completion wakes the task and the scheduler resumes it.

The current C99 runtime starts four blocking workers on first use. Shutdown and scope teardown must not free a task or its captured state while a blocking job still references it. Under the pthread scheduler, `rime_blocking_run` executes the operation inline.

### 5.3 Current native task layouts

In pthread mode, native backends currently emit pthread runtimes with backend-specific layouts. In custom scheduler mode, both native backends use the shared `rime_task` layout declared in `compiler/backend/scheduler_runtime.hpp`; it reserves offsets 16 (`ret_ptr`), 24 (`argblock`), 32 (`fn_addr`), 40 (`ret_kind`), and 48 (`started`) for native trampolines and stores scheduler state after those compatibility fields.

| Runtime | Type | Size | Fields |
| --- | --- | --- | --- |
| Native x86-64 (`x86_64_backend.cpp`) | `rime_task` | 40 bytes | 0 `pthread_t`, 8 `int started`, 12 `int joined`, 16 `void* ret_ptr`, 24 `void* (*fn)(void*)`, 32 `void* arg` |
| Native x86-64 | `rime_scope` | 32 bytes | 0 `rime_task** tasks`, 8 `size_t len`, 16 `size_t cap`, 24 `int cancelled` |
| Native x86-64 | `rime_chan` | 192 bytes | 0 buffer, 8 `elem_size`, 16 `cap`, 24 `head`, 32 `tail`, 40 `count`, 48 `int closed`, 56 mutex (40), 96/144 condition variables (48 each) |
| Native AArch64 (`aarch64_runtime.cpp`) | `rime_task` | 56 bytes | 0 `tid`, 8 `int joined`, 16 `retbuf`, 24 `argblock`, 32 `fn_addr`, 40 `ret_kind`, 48 `int started` |
| C99 scheduler (`mir_c99_backend.cpp`) | `rime_task` | runtime-dependent | `state`, `running`, `wake_pending`, `started`, `joined`, `lazy_pending`, `ctx`, fiber/`ucontext_t`, stack and stack size, scope, callable/arg, `ret_ptr`/`ret_size`, wait link, join waiters, I/O buffers |
| C99 scheduler | `rime_scope` | 40 bytes on 64-bit | 0 `rime_task** tasks`, 8 `size_t len`, 16 `size_t cap`, 24 `int cancelled`, 32 `rime_scheduler* sched` |

### 5.4 Target unified invariants

- One runtime owns task creation, lazy start, join, return storage, scope cleanup, channel wait queues, and blocking-pool handoff.
- Generated assembly must not hardcode task offsets that can drift from the runtime structure. Either define shared ABI constants or call runtime accessors.
- A task return value is stored in a runtime-owned `ret_ptr` buffer of `ret_size` bytes and is returned by join; the task must not be freed before its return buffer is consumed.
- Platform adapters own stack allocation and context switching (`ucontext` on POSIX, fibers on Windows), while scheduler policy stays shared.
- Channels must wake suspended senders/receivers on send, receive, and close.
- Scope teardown joins children and waits for in-flight blocking work before releasing task state.

### 5.5 Conformance contract

`tests/scheduler_conformance.sh` runs the same programs through the C99 and native backends under pthread, cooperative, and worker scheduler modes. It covers async await, blocking accept, channel stress, lazy futures, channel closure with suspended receivers, scope teardown with unfinished children, worker-pool saturation, lazy early return, and deterministic seed repeatability. Setting `RIME_REQUIRE_NATIVE_SCHEDULER=1` makes a native custom-scheduler fallback note a failure for non-blocking cases; blocking-I/O cases are allowed to use the C99 fallback until native blocking adapters land.

Multiple source-level waiters joining the same `Task` are not currently expressible because `Task<T>` is affine and joining moves the handle. Cancellation is currently a cooperative flag rather than an interrupt for blocked operations; both will need explicit ABI decisions if their semantics change.
