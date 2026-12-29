# Native Backend Scaling Plan

Date: 2026-12-29. Baseline: `b04e99e` (README advantages section pushed).

Status: Priority 1 complete. All 44 `tests/integration/*.rime` programs compile
natively with zero declines and match the C99 backend byte-for-byte. Aggregate
payload shapes (spawn arguments and returns, `Task.join` results, channels,
`Vec` and `Map`) are supported, including System V stack spill for excess
arguments and hidden return pointers for memory-class aggregates. A follow-up
robustness pass also added projected `str`/aggregate returns, region
allocation/writes of `str`, enum and `None` constants, enum/`cstr`/function-
pointer/handle printing, unit `Result` ABI handling and identity casts.
`make test` passes 238/238 in this container (21 optional clang strict-C checks
skipped when `clang` is absent; 259/259 with clang).

## Context

The native x86-64 backend (`compiler/backend/x86_64_backend.cpp`) currently
declines and falls back to the C99 backend on a significant share of
`tests/integration/`. A 44-program sweep (cache-bypassed with `--stats`)
categorizes the decline reasons as:

| Reason | Count | Programs |
|---|---|---|
| `native backend: unsupported rvalue` | 17 | cli_args, for_loop, http_get, https_self, json_array, json_unescape, map_keys, map_stdlib, str_find, str_methods, str_prefix, str_slice, str_trim_parse, tcp_self, vec_dynamic, vec_index, vec_stdlib |
| `function pointers are not supported` | 1 | extern_callback |
| `unsupported constant` | 1 | extern_cstr |
| `unsupported aggregate parameter` | 1 | extern_struct |

Note: an earlier cache-hit sweep reported 20 declines; the authoritative count
is taken from the `--stats` (cache-bypassed) re-run. The driver silently falls
back to C99 on decline, so exit codes alone never indicate native coverage.

## Priority ladder

### Priority 1 — all 44 integration programs native-clean

Ordered by leverage (programs unlocked per fix):

1. **`unsupported rvalue` (17 programs).** Locate the diagnostic
   (~x86_64_backend.cpp:4509) and enumerate which MIR rvalue kinds hit it.
   Expected candidates: container handle rvalues (Vec/Slice/String/Map),
   method-call results, indexing results, `.len()`-style calls. Implement
   rvalue support incrementally, smallest kind first.
2. **C-interop gaps (3 programs).** Function pointers (`extern_callback`),
   extern `cstr` constants (`extern_cstr`), aggregate extern parameters
   (`extern_struct`).
3. **Concurrency payload shapes (done).** Aggregate spawn arguments/returns,
   aggregate join results, aggregate channel values, and aggregate `Vec`/`Map`
   payloads are supported with System V classification, stack spill and hidden
   return pointers. Remaining native declines are constructs the C99 backend
   also rejects; see KNOWN_LIMITATIONS.md.

### Verification protocol (every batch)

- `make -j2` clean with `-Wall -Wextra -Werror`.
- Re-run the 44-program sweep with `--native --dev --stats`; declined count
  must strictly decrease (or stay, when deliberately deferred).
- Differential parity: for every newly native program, run it with `--native`
  and with the C99 backend and diff outputs — they must be byte-identical.
- `make test` stays fully green.

### Priority 2 — after 44/44

Status (2026-12-29): completed. The fresh 9-run harness is recorded in
`BENCHMARKS.md` (raw JSON: `benchmarks/results_rime_vs_c_2026-12-29.json`).

- Re-run the full Rime-vs-C benchmark harness and update BENCHMARKS.md and
  the README binary-size/backend-coverage claims (honesty protocol: include
  any regressions).
- Update KNOWN_LIMITATIONS.md to reflect the new coverage.

## Method rules

- Always probe native coverage with `--stats`; the shared content-addressed
  build cache hides decline notes otherwise.
- One commit per logical change, message convention
  `Support <feature> in native x86-64 backend`.
- The native backend declines with diagnostics rather than miscompiling;
  parity diffs are the safety net for incremental expansion.
- Keep all work inside the established positioning (MVS, scoped regions,
  structured concurrency, fast compiler, direct C interop, no GC, tiny
  binaries). No language redesign.