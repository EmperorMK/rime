# Benchmarking Suite Directory

Status: **Programs restored after a workspace rollback.** The five workloads
(`fib`, `primes`, `collatz`, `mandelbrot`, `match_eval`) live in
`benchmarks/programs/` as `.rime`, `.c`, `.cpp`, `.go`, `.rs` and `.zig`
sources. Recorded measurements and the honest conclusions are in
`BENCHMARKS.md`. The container benchmark measurements are indicative only.

## Fairness & Reproducibility Protocol
1. Never publish simulated, estimated, or extrapolated numbers.
2. Record exact compiler versions, flags, OS kernel, CPU, RAM, and bare-metal vs. virtualized environment on every run. *(Note: Local workspace is gVisor `4.19.0-gvisor`, 2 vCPUs, 4 GiB RAM — unsuitable for final comparative benchmarks against bare-metal Rust/C/C++/Zig/Go.)*
3. Compare equivalent algorithms and equivalent optimization profiles (`release` vs. `-O3` / `ReleaseFast`).
4. Publish both wins and losses honestly.
5. Target workloads (Phase 9): JSON parsing, HTTP server, DB operations, compression, string processing, concurrent task execution, file processing, networking, cryptography, memory-intensive data structures.
