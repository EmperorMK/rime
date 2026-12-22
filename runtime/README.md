# Runtime Directory

Status: **Phase 0 — Reserved (Implementation begins Phase 6)**

Two-mode runtime architecture:
- **Runtime-free core:** Zero heap allocation, no OS scheduler required; supports embedded/kernel targets and state-machine `async` polling.
- **Optional application runtime:** Lightweight M:N work-stealing task scheduler, structured `scope` cancellation trees, and async I/O event loop integration.
