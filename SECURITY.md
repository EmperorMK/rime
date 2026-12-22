# Rime Security

Phase 9 security audit of the Rime compiler and its tooling. This document
records the threat model, what was checked, findings, and their status. It
describes the current code only; it does not claim more than was verified.

## Threat model

- The compiler processes **untrusted source text** (`rime check`, `lint`, `fmt`,
  `doc`, `test`, `lsp`). These modes must never crash, hang, or read/write files
  outside the requested inputs.
- `rime run`/`build` additionally compiles and executes generated C through the
  host C toolchain and runs the produced binary. Running untrusted programs is
  inherently unsafe; use `rime check` to analyze untrusted code.
- A **local attacker on the same machine** who can create files in the shared
  temporary directory is considered when the compiler writes intermediate files.
- The compiler is not a sandbox: `extern "C"`, `@c_include`, `unsafe`, and
  `comptime` are user-requested capabilities.

## What was checked

- Full test suite under AddressSanitizer + UndefinedBehaviorSanitizer
  (`build/rime-san`, `make test`): 124/124 passing, no sanitizer reports.
- Random-input and mutation fuzzing of `rime check` under ASan/UBSan
  (`tests/fuzz_check.py`): 1,000 iterations across seeds 1 and 2 after the fix
  (0 crashes, 0 timeouts, 0 sanitizer reports).
- Manual review of the driver (`compiler/driver/main.cpp`), module loader
  (`compiler/semantic/modules.cpp`), parser, and tooling for unsafe input handling.
- Adversarial nesting inputs (100,000 nested parentheses and `if` blocks).
- Memory-limit and recursion behavior of the parser and comptime evaluator.

## Findings

### 1. Stack exhaustion on deeply nested input - FIXED

Untrusted input with 100,000 nested `if` blocks crashed the compiler with
SIGSEGV (rc 139) before a diagnostic could be printed. The parser now tracks
recursion depth (`Parser::kMaxNesting = 512`) for expressions, types, and blocks,
reports `E0150: nesting too deep (limit 512)`, and recovers without crashing.
Verified: the same inputs now exit 1 with `E0150`. A regression test generates a
20,000-deep program and asserts `E0150` under the sanitizer build
(`tests/run_tests.sh`).

### 2. Predictable temporary file names - FIXED

`rime run`/`build` wrote intermediate files to `/tmp/rime_out_<pid>.c`,
`/tmp/rime_out_<pid>.o`, and `/tmp/rime_bin_<pid>`. A local attacker could
pre-create those names (e.g. as symlinks) and influence what the compiler writes
or executes. The driver now creates a private directory with `mkdtemp`
(mode 0700, unpredictable name) and keeps the C file, object, and run binary
inside it; the directory is removed on every exit path. Manifest builds still
write to the project's `target/` directory by design.

### 3. Shell command construction - MITIGATED, reviewed

The driver invokes the C compiler through `std::system`. Every interpolated
value (compiler path from `--cc`/`CC`, input/output paths, `--link` library
names) is passed through `shell_quote`, which wraps in single quotes and escapes
embedded single quotes. No unquoted user input was found. Users should still
treat `--cc`/`CC` as trusted configuration, since it selects an executable.

### 3. Comptime evaluation bounds - PRESENT

`comptime` evaluation is step-limited and reports `E0330` on runaway loops
(covered by `tests/negative/comptime_infinite_loop.rime`), preventing an
untrusted program from hanging the compiler in a compile-time loop.

### 4. Module import cycles - REJECTED

Circular `use` imports are rejected with a clear diagnostic (`E0602`, e.g.
`circular import: main.rime -> cycle_mod.a -> cycle_mod.b -> cycle_mod.a`)
instead of silently duplicating modules or producing confusing duplicate-definition
errors. The loader tracks the active import chain by canonical path and stops on
the first cycle; `tests/negative/circular_import.rime` covers it.

### 5. Resource exhaustion - LIMITED MITIGATION

The nesting guard bounds recursion. There is no explicit input-size cap, and
very large inputs can still consume memory/time proportional to their size
(spans are 32-bit, so inputs are effectively limited to 4 GiB). The cgroup
limits of the host provide a backstop. Treat this as a known limitation.

### 6. Parser error recovery could loop forever - FIXED

Fuzzing `rime check` found that `fn t({` followed by a line starting with `=`
made the parser loop forever: `Parser::parse_fn_decl` broke out of parameter
parsing at `{`, `parse_block` parsed `=` as a statement, and
`synchronize_stmt()` returned immediately because the `=` token had
`newline_before`, so `parse_block` retried the same token and appended a
diagnostic on every iteration until `std::bad_alloc` (or the OOM killer).
`parse_program` and `parse_match` had the same pattern. All three loops now
force progress (`advance()`) when error recovery leaves the token position
unchanged. Verified: the 8-byte repro now exits 1 with `E0105`/`E0113`, the
original fuzz inputs terminate, the regression test runs under a 5-second
timeout in `tests/run_tests.sh`, and 1,000 fuzz iterations are clean.

## Known remaining risks

- The LSP reads JSON-RPC from stdin; it was exercised with the tooling test but
  not fuzzed. `rime check` fuzzing is available as `tests/fuzz_check.py`
  (requires `build/rime-san`).
- `rime test` writes a synthesized runner named `rime_test_<pid>.rime` into the
  test file's directory (falling back to the temp directory). A hostile
  directory could interfere; run tests only in directories you control.
- Generated C is compiled by the host toolchain with the user's privileges; the
  compiler does not sandbox `extern "C"` code or `@c_include` headers.
- No signed releases or supply-chain verification exists yet.

## Reporting

Security issues should be reported privately to the project maintainers with a
minimal reproducer and the affected version (`rime --help` prints it).
