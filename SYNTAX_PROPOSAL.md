# Rime Syntax Proposal (Phase 1 Draft)

> **Language:** Rime (`0.1.0-stable`)  
> **Status:** Experimental Syntax Under Evaluation (`examples/*.rime`)  
> **Design Goals:** Readable, low visual noise, LL(1)/Pratt-friendly for ultra-fast parsing, distinct identity (not Rust with renamed keywords).

---

## 1. Key Syntax Decisions (vs. Rust / Zig / Swift / Go)

| Construct | Rime Syntax | Rationale |
| :--- | :--- | :--- |
| Semicolons | **Optional newlines** (explicit `;` allowed on one line) | Cleaner visual density; newline-insensitive inside `()`, `[]`, `{}`. |
| Variable bindings | `let x = 1` (immutable), `var y = 2` (mutable), `const Z = 3` | Immediately distinguishes immutable, mutable, and compile-time values. |
| Function declaration | `fn name(a: i32, inout b: Vec<i32>, move c: Buf) -> Result<i32, Err>` | Zero lifetime sigils (`'a`); explicit ownership mode right on the parameter. |
| Call-site mutability | `push(inout items, x)` (free fn) / `items.push(x)` (method receiver auto-`inout`) | Prevents hidden mutation on free functions while keeping fluent method chains crisp. |
| View/borrow return | `view fn get(read self, key: str) -> Value?` | Single-keyword signal that returned projection borrows `self` (no `'a`!). |
| Blocks & Conditions | `if cond { ... }`, `for item in items { ... }`, `while cond { ... }`, `loop { ... }` | No required parentheses around conditions; mandatory braces eliminate dangling-`else` bugs. |
| Types & Nullability | `T?` (`Option<T>`), `Result<T, E>`, `str`, `[T]`, `[T; N]` | Concise, unambiguous, non-null by default. |
| Error propagation | `expr?` and `expr or return err` / `expr or else { ... }` | Covers both quick propagation and inline recovery without deeply nested `match`. |
| Generics | `struct Map<K: Hash + Eq, V>` / `fn id<T>(x: T) -> T` | Familiar, readable; zero `::<T>` turbofish required in expressions (parser disambiguates `<T>` before `(`). |
| Pattern matching | `match val { Ok(v) => v, Err(e) => return Err(e) }` | Exhaustive, expression-oriented, clean comma-optional newline arms. |
| Scoped regions | `region r { let node = r.alloc(Node { ... }) }` | First-class, unmistakable arena lifetime boundary. |
| Structured concurrency | `scope \|s\| { let t = s.spawn(...); await t }` | Lexical task tree mirrors lexical region tree. |
| Async & await | `async fn ...` + prefix `await expr` (or chained `expr.await` — evaluating in examples) | Prefix `await expr` reads cleanly left-to-right for single calls; `.await` chains cleanly on pipelines. *Current draft uses prefix `await` for clarity, pending example review.* |
| Compile-time execution | `comptime { ... }`, `comptime fn ...`, `@size_of(T)` | Clearly marks compile-time boundaries without macro magic. |
| Unsafe boundary | `unsafe { ... }`, `unsafe fn ...` | Auditable, minimal keyword footprint. |
| Comments | `// line`, `/* nested /* block */ */`, `/// doc` | Standard, supports nested block comments (unlike C). |
| Strings | `"utf-8 {interp}"`, `r"raw\nstring"` | Built-in safe interpolation (compile-time checked format); zero printf UB. |
| Effects / Contracts | `@pure`, `@noalloc`, `@noio`, `@effects(alloc)` | Lightweight attribute prefix on functions/modules. |

---

## 2. Readability & Parser Complexity Check

1. **Zero significant indentation:** Braces keep formatter/parser trivial and immune to copy-paste whitespace bugs.
2. **LL(1)/Pratt parseable in a single pass:** Distinct leading keywords (`fn`, `struct`, `enum`, `trait`, `let`, `var`, `const`, `type`, `use`, `region`, `scope`, `match`, `unsafe`, `comptime`) give near-instant fault-tolerant error recovery for LSP support.
3. **Optional semicolons with simple ASI rule:** A newline terminates a statement only when parentheses/brackets are balanced and the next token cannot continue a binary expression or chain (`.`, `=>`, `|`, `or`). Eliminates Go's forced-opening-brace quirks while keeping code uncluttered.
4. **No `'` lifetime tokens:** Lexer treats `'` exclusively as character literal delimiter (`'a'`, `'\n'`).

---

## 3. Experimental Validation Programs (`examples/`)

Six programs test this syntax under real systems workloads before Phase 2 locks the parser:
1. `examples/cli_parser.rime` — Flag parsing, `enum` commands, `Result`, `match`, string slices.
2. `examples/arena_ast.rime` — Recursive/cyclic AST built inside a scoped `region` with O(1) teardown.
3. `examples/graph_bfs.rime` — Cyclic graph using `Pool<Node>` generational handles & BFS queue.
4. `examples/worker_pool.rime` — Structured `scope`, borrowed stack captures, bounded `channel`, cancellation.
5. `examples/custom_allocator.rime` — Explicit `Allocator` trait, `@noalloc` hot path, `unsafe` slab internals.
6. `examples/http_handler.rime` — Request-scoped `region`, zero-copy header slicing, `async` I/O, `?` propagation.

### Evaluation Criteria (Recorded After Phase 1 Review)
- Zero parser ambiguities in all 6 programs.
- Every program compiles conceptually under `MEMORY_MODEL.md` with **zero `'a` annotations**.
- Noticeable reduction in boilerplate vs. equivalent idiomatic Rust (verified once Phase 2–5 allow real compilation and line/token counting).
