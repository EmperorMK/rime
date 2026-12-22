# Examples Directory

Status: **Working programs (Phase 8)** — every file here compiles and runs with the current compiler (`rime run examples/<file>.rime`), and `tests/run_tests.sh` checks their exact output.

| File | Demonstrates |
| :--- | :--- |
| `cli_parser.rime` | enums with payloads, `match` on `str`, `Result`, `use std.string` |
| `arena_ast.rime` | lexical `region`, `r.alloc`, `read`/`write`, `use std.math`, `use std.io` |
| `graph_bfs.rime` | structs with `inout` parameters, shortest-path search, `match` |
| `worker_pool.rime` | `scope`/`spawn`, `Channel<i64>`, `AtomicI64`, `use std.math` |
| `custom_allocator.rime` | traits, generic code, regions, `use alloc.arena` |
| `http_handler.rime` | `extern "C"` C ABI calls, `use std.string`, routing with `match` |

Note: the Phase 1 sketches these files originally contained used syntax that is not implemented yet (slices, `async`/`await`, `Vec`, `Pool`, string methods, struct variants). The current versions are honest, runnable programs in the implemented subset.
