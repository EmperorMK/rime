# Docs index

Rime's docs read in order. Start at the README quickstart, then follow this path.

## Learn the language

1. [`LANGUAGE_SPEC.md`](./LANGUAGE_SPEC.md) — grammar, declarations, statements, expressions
2. [`TYPE_SYSTEM.md`](./TYPE_SYSTEM.md) — types, traits, generics, comptime
3. [`MEMORY_MODEL.md`](./MEMORY_MODEL.md) — ownership, borrows, regions
4. [`CONCURRENCY_MODEL.md`](./CONCURRENCY_MODEL.md) — tasks, channels, cancellation
5. [`docs/SYNTAX_PROPOSAL.md`](./docs/SYNTAX_PROPOSAL.md) — the syntax decisions behind the spec

## Build with it

1. [`COMPILER_OPTIONS.md`](./COMPILER_OPTIONS.md) — every CLI flag and backend switch
2. [`DIAGNOSTICS.md`](./DIAGNOSTICS.md) — every error and warning code (`rime explain <CODE>`)
3. [`editors/README.md`](./editors/README.md) — grammar and editor setup
4. [`compiler/README.md`](./compiler/README.md) — compiler internals map
5. [`docs/SCALING_PLAN.md`](./docs/SCALING_PLAN.md) — how the native backend coverage plan works

## Trust the claims

1. [`BENCHMARKS.md`](./BENCHMARKS.md) — measured medians vs gcc-compiled C
2. [`docs/PERFORMANCE_PLAN.md`](./docs/PERFORMANCE_PLAN.md) — how those numbers were produced
3. [`KNOWN_LIMITATIONS.md`](./KNOWN_LIMITATIONS.md) — what Rime does not do yet
4. [`SECURITY.md`](./SECURITY.md) — reporting and threat model

## Process and history

1. [`ROADMAP.md`](./ROADMAP.md) — what is done and what is in progress
2. [`DECISIONS.md`](./DECISIONS.md) — why the design is the way it is
3. [`docs/TECHNICAL_RISKS.md`](./docs/TECHNICAL_RISKS.md) — open risks and questions
4. [`docs/RESEARCH.md`](./docs/RESEARCH.md) — the comparison work the design started from
5. [`docs/TECHNICAL_PROPOSAL.md`](./docs/TECHNICAL_PROPOSAL.md) — the original execution plan
6. [`LANGUAGE_COMPARISON.md`](./LANGUAGE_COMPARISON.md) — Rime next to Rust, Go, and C