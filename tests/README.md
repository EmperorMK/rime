# Test Suite Directory

Run everything with `make test` (builds `build/rime` and `build/rime-san`, then runs `tests/run_tests.sh`).

Layout:
- `integration/` — end-to-end programs executed with `rime run`; each expected output is checked against `tests/run_tests.sh` for both the optimized binary and the ASan+UBSan build.
  - `modules_stdlib.rime` — Phase 8 `use core.* / alloc.* / std.*` imports, selective imports, `pub` exports.
  - `extern_c.rime` — Phase 8 `extern "C"` declarations, `@c_include`, and `str` ABI passing.
  - `extern_struct.rime` — Phase 8 structs by layout across the C ABI (`@c_name`, struct return and by-value parameter).
  - `cli_args.rime` — `main(args: Args)` argv handle and `rime run -- <args>` forwarding.
  - `file_io.rime` — `file_open`/`is_open`/`read_line`/`read_all`/`write`/`flush`/`close` plus `std.fs` helpers.
  - `string_dynamic.rime` — dynamic `String` growth, `push`/`push_char`/`clear`/`as_str` plus `alloc.string` helpers.
  - `match_cleanup.rime` — match expressions returning owned `String` values only clean up the selected arm and free the result exactly once.
- `negative/` — compile-fail tests executed with `rime check`, verifying the expected error code is reported:
  - Phase 8: `missing_module` (`E0601`), `circular_import` (`E0602`), `unknown_import_name` (`E0603`), `import_private` (`E0603`), `extern_bad_abi` (`E0143`), `extern_with_body` (`E0144`), `extern_generic` (`E0207`).
  - `private_mod/secret.rime` is a module fixture used by `import_private.rime`; `cycle_mod/` is the fixture for the circular-import ban.
- `adversarial_memory/` — ownership, move, aliasing, region escape, effect and `unsafe` violations.
- `adversarial_concurrency/` — data-race, alias, task escape and structured-concurrency violations.

`tests/run_tests.sh` also covers:
- CLI mode smoke checks (`--tokens`, `--ast`, `--mir-raw`, `--mir --release --stats`, `--dev`, `--release`, `--legacy-c99` parity).
- Phase 7 tooling checks (`init`, build cache, manifest run, test runner, `fmt`, `lint`, `doc`, `lsp`).
- Examples (`examples/*.rime` must compile, run, and produce the expected output).
- Phase 8 interop checks: `--emit-h` header generation, `--lib` static library, `--shared` shared library (linked and called from a C consumer), legacy C99 library build, and `--emit-c --lib` external linkage.

Current status: `make test` → 425 passed, 0 failed with clang (389 without optional clang strict-C checks).
- `aarch64_native.sh` — native AArch64 backend checks for all 64 runnable integration programs (including >8 register arguments on the stack): `bash tests/aarch64_native.sh [build/rime]` (on Linux aarch64 runs `rime run --native`; on Linux x86-64 with `aarch64-linux-gnu-gcc` + `qemu-aarch64` cross-builds and runs under QEMU, skipping TLS cases unless arm64 OpenSSL development libraries are available; skips without the cross toolchain).
- `macho_cross.sh` — emits and assembles every runnable integration program as macOS Mach-O for both x86-64 and arm64 with clang (no Apple SDK or execution required): `bash tests/macho_cross.sh [build/rime]`.
- `macos_native.sh` — native macOS parity checks for all 64 runnable integration programs against the portable C99 backend: `bash tests/macos_native.sh [build/rime]` (skips off Darwin; used by the CI `native-macos` jobs).
- `windows_cross.sh` — emits and assembles every runnable integration program as Windows x86-64 and AArch64 COFF with clang (no Windows SDK or execution required): `bash tests/windows_cross.sh [build/rime]`.
- `windows_native.sh` — native Windows x86-64 parity checks for all 64 runnable integration programs against the portable C99 backend: `bash tests/windows_native.sh [build/rime]` (skips off Windows/MSYS2; used by the CI `native-windows` job).
- `scheduler_conformance.sh` — runs shared scheduler behavior tests (`tests/scheduler_*.rime`, `tests/conformance/*.rime`) through the C99 and native backends under pthread, cooperative, and worker scheduler modes: `bash tests/scheduler_conformance.sh [build/rime]`. Set `RIME_REQUIRE_NATIVE_SCHEDULER=1` to fail if native custom scheduler modes fall back to C99 for non-blocking cases; blocking-I/O cases are allowed to use the C99 fallback until native blocking adapters land.
- `mir_analysis_test.cpp` — standalone unit tests for the shared MIR analysis layer (CFG, use/def, liveness, per-instruction liveness, call-site liveness, `LocalBitSet`), compiled and run by `run_tests.sh`.
- `cross_matrix.sh` — standalone host/cross compiler matrix: `bash tests/cross_matrix.sh [build/rime]` (detects `gcc`/`cc`, `clang`, `aarch64-linux-gnu-gcc` and optional `qemu-aarch64`; skips absent toolchains).
- `lsp_smoke.py` — standalone LSP smoke test: `python3 tests/lsp_smoke.py ./build/rime` (framed JSON-RPC; checks initialize capabilities, didOpen diagnostics, documentSymbol, shutdown/exit).
