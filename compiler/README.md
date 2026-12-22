# Compiler Pipeline Directory

Status: **Phases 2–7 implemented; Phase 8 in progress** (module loader added).

Modules with explicit stage interfaces:
- `lexer/` — Zero-copy tokenizer with byte-offset source spans.
- `parser/` — Fault-tolerant recursive-descent / Pratt parser into flat AST arena.
- `ast/` — Immutable index-addressed AST node definitions.
- `semantic/` — `resolver.cpp` (name resolution, types, traits, generic instantiation, comptime), `modules.{hpp,cpp}` (Phase 8 `use` module loader that merges `pub` module items into one compilation unit).
- `ownership/` — Affine move tracking, projection exclusivity, region/effect analysis, drop insertion.
- `mir/` — Flat-arena MIR (`mir.cpp`), AST→MIR lowering (`lower.cpp`), MIR verifier, optimizer (`opt.cpp`).
- `backend/` — ISO C99 backends: `mir_c99_backend.cpp` (primary, consumes MIR) and `c99_backend.cpp` (legacy direct AST backend, kept for `--legacy-c99` parity). Both support library mode (`extern` linkage for `pub` functions) and `@c_include` headers.
- `tooling/` — `init`, manifest/cache, `fmt`, `lint`, `doc`, `test`, `lsp`.
- `driver/` — CLI, build/run pipeline, C compiler invocation (`--cc`, `--link`, `--lib`, `--shared`, `--emit-h`, `--emit-c`), incremental build cache.
- `diagnostics/` — Source files, spans, line/column mapping, diagnostic rendering.

Planned: `types/`, `borrow/`, `hir/`, `optimization/` split out as separate directories; pluggable Cranelift/LLVM backends.
