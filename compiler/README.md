# Compiler Pipeline Directory

Status: **0.1.0-stable**; module loader, C ABI interop, MIR, native x86-64 backend, and native AArch64 backend implemented (Linux, macOS, and Windows x86-64 via MSYS2). See [`../ROADMAP.md`](../ROADMAP.md).

Modules with explicit stage interfaces:
- `lexer/` — Zero-copy tokenizer with byte-offset source spans.
- `parser/` — Fault-tolerant recursive-descent / Pratt parser into flat AST arena.
- `ast/` — Immutable index-addressed AST node definitions.
- `semantic/` — `resolver.cpp` (name resolution, types, traits, generic instantiation, comptime), `modules.{hpp,cpp}` (`use` module loader that merges `pub` module items into one compilation unit).
- `ownership/` — Affine move tracking, projection exclusivity, region/effect analysis, drop insertion.
- `mir/` — Flat-arena MIR (`mir.cpp`), AST→MIR lowering (`lower.cpp`), MIR verifier and optimizer (`opt.cpp`), and shared analysis (`analysis.cpp`: CFG successors/predecessors, whole-local use/def, block and per-instruction liveness, call-site live-across sets, address-taken tracking, and `LocalBitSet`).
- `backend/` — ISO C99 backends: `mir_c99_backend.cpp` (primary, consumes MIR) and `c99_backend.cpp` (legacy direct AST backend, kept for `--legacy-c99` parity). Both support library mode (`extern` linkage for `pub` functions) and `@c_include` headers. Native backends: `x86_64_backend.cpp` (System V AMD64 for Linux ELF and macOS Mach-O, Win64 ABI support for Windows COFF, full integration coverage) and `aarch64_backend.cpp` + `aarch64_emitter.cpp` + `aarch64_codegen.cpp` + `aarch64_runtime.cpp` (AAPCS64 for Linux ELF and macOS Mach-O, full integration coverage); `native_target.cpp` selects GNU-as, Mach-O, or Windows COFF output, handles macOS symbol/section rewriting, and generates Win64 ABI runtime thunks. Shared cooperative/worker scheduler source: `scheduler_runtime.hpp`; backend scheduler options: `runtime_options.hpp`; native companion C runtime: `native_runtime.hpp`.
- `tooling/` — `init`, manifest/cache, `fmt`, `lint`, `doc`, `test`, `lsp`.
- `driver/` — CLI, build/run pipeline, C compiler invocation (`--cc`, `--link`, `--lib`, `--shared`, `--emit-h`, `--emit-c`), incremental build cache.
- `diagnostics/` — Source files, spans, line/column mapping, diagnostic rendering.

Planned: `types/`, `borrow/`, `hir/`, `optimization/` split out as separate directories; pluggable Cranelift/LLVM backends.
