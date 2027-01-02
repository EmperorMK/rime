# Known Limitations

Honest list of what Rime does not do yet, as of 2026-12-30 (see [`ROADMAP.md`](./ROADMAP.md) for what is in progress).
Nothing here is claimed as implemented elsewhere.

## Language and compiler

- **Module system:** module-owned items (functions, constants, structs, and enums) are
  registered in per-module scope tables with module-suffixed C symbols. Two modules
  can export the same name: unqualified `use` imports select names, a module's
  own items resolve in its own scope first, and functions can be called
  explicitly as `module.fn(...)` (nested paths like `pkg.mod.fn(...)` are
  supported). Importing two modules that export the same unqualified name is
  rejected with `E0605`; qualify the call with the module path. `pub(pkg)`
  limits an item to its own package (modules sharing the defining module's
  source directory). Circular `use` imports are rejected with `E0602`.
- **Package manager uses local/static registries only:** manifests can declare
  dependencies under `[dependencies]` (`name = { path = "../dep" }`, the
  shorthand `name = "../dep"`, or `[dependencies.name]` with `path` and/or
  `version`), resolved transitively. Path dependencies resolve relative to the
  declaring manifest. Registry dependencies use `version = "..."` and resolve
  from `RIME_REGISTRY`: either a directory tree `<root>/<name>/<version>/`
  (default `$XDG_CACHE_HOME/rime/registry` or `~/.cache/rime/registry`) or a
  static HTTP(S) URL serving `<root>/<name>/index` and
  `<root>/<name>/<version>.tar.gz` (cached under `RIME_REGISTRY_CACHE` or the
  registry cache directory; requires `curl` and `tar`). Version constraints
  support `=`, `>`, `>=`, `<`, `<=`, `^`, `~`, comma-separated terms, and
  `*`; the highest satisfying version is selected. `rime.lock` records resolved
  versions, sources, and FNV-1a checksums, and pins registry versions across
  builds. Missing packages, unsatisfied constraints, cycles, conflicting
  duplicate names, tampered registry packages, and lockfile parse errors are
  rejected. A dependency name is a module prefix (`use dep`, `use dep.mod`),
  and the build cache key includes dependency metadata, versions, sources,
  and checksums. `rime publish [dir] --registry <dir|url>` publishes a package
  (local registries copy `<name>/<version>/`; HTTP(S) registries use an
  authenticated `PUT` with `Authorization: Bearer` from `RIME_REGISTRY_TOKEN`
  or `--token`). `tools/registry_server.py` is a reference hosted registry
  server with public `GET`/`HEAD` and token-authenticated `PUT` for package
  tarballs and index files. A dependency name is a module prefix (`use dep`,
  `use dep.mod`), and the build cache key includes dependency metadata,
  versions, sources, constraints, and checksums. Version constraints are
  unified across the dependency graph, including transitive diamond
  requirements, and unsatisfiable combinations report the merged constraint
  list. There is no global public registry service and no package signing.
- **Dynamic containers are partial:** `Vec<T>` and `Slice<T>` exist as handles
  (`vec<T>(cap)`, `.len()`, `.capacity()`, `.is_empty()`, `.push`, `.get`, `.pop`,
  `.set`, `.as_slice()`, `.slice(a, b)`, `.clear()`), plus postfix indexing `v[i]` for `Vec<T>` and `args[i]` for `Args` (i64 index, bounds-checked
  and aborts with `panic: index out of bounds` on OOB). Both the C99 and native
  x86-64 backends support the Vec core, `.set`, Slice operations, and `Args`
  indexing. `Map<K, V>` exists as a handle
  (`map<K, V>(cap)`, `.len()`, `.is_empty()`, `.insert(k, v)`, `.get(k)`,
  `.contains(k)`, `.remove(k)`, `.clear()`), on both backends, with keys
  hashed as raw bytes and `str` keys hashed by content. Element destructors run when a
  container is freed, cleared, overwritten (`.set`, `.insert` on an existing
  key), or modified by `.remove`: managing handles (`String`, `File`, nested
  containers, channels, atomics, TCP/TLS handles) and user `Drop` types are
  released on both the C99 and native x86-64 backends. Pushing or inserting a
  managed handle transfers its cleanup ownership to the container. Slices are non-owning views with
  a borrow-checked lifetime tied to their source Vec: the ownership pass tracks each
  `Slice<T>` binding to the Vec it views (including slice aliases) with non-lexical last-use
  analysis. Mutating the Vec (`.push`, `.pop`, `.set`, `.clear`) or passing it to a call while a
  slice is still live is rejected (`E0440`); returning or otherwise letting a slice outlive the
  Vec's scope is rejected (`E0441`, `E0442`); passing a Vec and a slice of it to the same call
  is rejected (`E0443`); storing or sending a slice in a struct, container, channel, or spawned
  task is rejected (`E0444`); and slicing a temporary Vec is rejected (`E0445`). Slices are
  still invalidated by Vec growth. Fixed inline arrays `[T; N]` (`N >= 0`) are
  supported as stack/inline aggregates: literals `[e0, e1, ...]`, indexed
  reads and writes with bounds checks that abort on out-of-bounds, `.len()`,
  storage in structs, parameters and returns, and copy semantics when the
  element type is copyable. Empty arrays (`[T; 0]` and typed `[]`) are
  supported, arrays expose `.as_slice()` and `.slice(start, end)`, and
  array-typed constants are lowered as inline aggregates. `str` plus the built-in growable `String`
  handle are the string types. `str`
  values come from literals, the built-in `read_line()`/`read_all()` stdin
  readers, file reads on `File` handles (backed by runtime buffers, valid until
  the next read on the same stream), `String.as_str()` (valid while the String
  is alive and unmodified), and the `Args` handle passed to `main`.
- **Dynamic String is basic:** built-in `string_new() -> String` and
  `string_from(str) -> String`; methods `.len() -> i64`, `.is_empty() -> bool`,
  `.push(data: str)`, `.push_char(c: char)`, `.clear()`, `.as_str() -> str`;
  automatically freed at scope exit. `std.alloc.string` adds `concat`, `join3`,
  and `repeat`; `std.string` wraps the built-in `str` methods as
  `trim`, `contains`, `starts_with`, `ends_with`, `find`, `rfind`,
  `slice`, and `parse_i64_or`. There is no indexing or slicing on `String`
  itself (use `.as_str()` with `str.slice`), and no conversion from `String`
  to an owned `str`.
- **File IO is basic:** built-in `file_open(path, mode)` returns a `File` handle
  with `.is_open()`, `.read_line()`, `.read_all()`, `.write(data)`,
  `.seek(offset, whence) -> i64`, `.tell() -> i64`, `.flush()`, and
  `.close()` (auto-closed at scope exit), plus `std.fs` helpers `read_file`,
  `read_file_or`, `read_file_or_empty`, `write_file`, `append_file`,
  `copy_file`, `exists`, `create_dir`, `remove_dir`, `remove_file`,
  `rename_path`, and `file_size`, with `SEEK_SET`/`SEEK_CUR`/`SEEK_END`
  constants. There is no directory listing or binary buffer type yet.
- **Time, environment, and process are basic:** `std.time` exposes
  `unix_seconds()`, `sleep_ms(ms)`, `is_leap_year(year)`, `utc_from_unix(seconds)`
  returning a `UtcTime` struct, and `unix_from_utc(year, month, day, hour, minute,
  second)`; `std.env` exposes `env_get`, `env_or`, `env_is_set`, `env_set`, and
  `env_unset` via libc `getenv`/`setenv`/`unsetenv`; `std.process` exposes
  `run_shell(command)` and `process_id()` via libc `system`/`getpid`. There are
  no timezone/local-calendar APIs, monotonic clock, or signal/pipe handling yet.
- **Networking is basic:** TCP only. `tcp_connect(host, port)` returns a
  `TcpStream` handle with `.is_open()`, `.send(data) -> i64`,
  `.recv(max) -> str?` (runtime buffer, valid until the next receive), and
  `.close()`. `tcp_listen(host, port)` returns a `TcpListener` with
  `.is_open()`, `.port()` (the bound port, useful with port 0), `.accept()`,
  and `.close()`. UDP is available through `udp_bind(host, port)` and
  `udp_connect(host, port)`, which return a `UdpSocket` handle with
  `.is_open()`, `.port()`, `.send(data) -> i64`,
  `.send_to(host, port, data) -> i64`, `.recv(max) -> str?` (runtime buffer,
  valid until the next receive), and `.close()`. UDP `recv` returns
  `Some("")` for a zero-length datagram; `send_to` resolves the destination
  each call; handles are auto-closed at scope exit. Implemented on the C99,
  native x86-64, and native AArch64 backends. HTTP/1.1 client and server
  helpers live in `std.http`, including
  `Connection: keep-alive` building, `http_read_response`, chunked transfer
  encoding (`http_is_chunked`, `http_chunked_body_complete`,
  `http_chunked_body_end`, `http_chunked_decode_body`, `http_decoded_body`,
  `http_response_chunked`, `http_send_response_chunked`), `http_serve_keepalive`,
  and HTTP/1.1 pipelining (`http_message_end`, `http_has_framing`,
  `http_take_message`, `http_read_request_buffered`,
  `http_read_response_buffered`, `http_serve_pipelined`). Pipelined reads keep
  leftover bytes in a caller-owned `String` and require Content-Length or
  chunked framing; close-delimited responses drain until EOF and cannot be
  followed by another response.
- **TLS is minimal:** `tls_connect(host, port)` and
  `tls_connect_insecure(host, port)` return a `TlsStream` handle with
  `.is_open()`, `.send(data) -> i64`, `.recv(max) -> str?` (runtime buffer,
  valid until the next receive), and `.close()`. Certificate verification is
  ON by default (`SSL_VERIFY_PEER` plus hostname checking against the system
  trust store); `tls_connect_insecure` disables it for self-signed test
  servers only and is unsafe for production. `tls_listen(host, port,
  cert_path, key_path)` returns a `TlsListener` handle with `.is_open()`,
  `.port()` (the bound port, useful with port 0), `.accept() -> TlsStream`,
  and `.close()`. Listener and stream handles are auto-closed at scope exit.
  The listener owns its OpenSSL `SSL_CTX` reference; accepted streams keep
  their own OpenSSL context reference through `SSL_new`, so closing the
  listener before an accepted stream is safe (covered by the TLS server test).
  Each accepted stream owns its `SSL*` and socket descriptor. Implemented on
  the C99, native x86-64 and native AArch64 backends. There are no HTTPS
  server helpers in `std.http` yet.
- **Generic and trait coverage is partial:** no associated types, no operator
  traits, no struct-pattern variants (enum variants carry at most one payload).
- **C ABI:** `extern "C"` supports scalar types, `str`
  (passed as `const char*`), `cstr` (a non-owning `const char*` view;
  parameters are `const char*` and extern returns are `char*`; `to_cstr` makes
  a NUL-terminated heap copy and `cstr_to_str` views one as `str`), function
  pointers, and structs by layout (natural field order, scalar/`str`/`cstr`
  fields only). A Rime `struct` can bind to a C header type with
  `@c_name("div_t")`, using that C type directly instead of emitting a typedef.
  Nested structs, unions, bitfields and variadic C functions are not supported.
- **Cross-compilation** works through the C compiler override (`--cc`/`CC`),
  which selects the portable C99 backend; there are no target triples in the
  compiler itself. Verified with host `gcc` and `clang`, and cross
  `aarch64-linux-gnu-gcc` compiling `hello`, `vec_index`, `for_loop` and
  `modules_stdlib` with `-std=c99 -Wall -Wextra -pedantic -Werror` (and via
  `rime build --cc`), with the aarch64 binaries executed under
  `qemu-aarch64 -L /usr/aarch64-linux-gnu`; repeat the matrix with
  `tests/cross_matrix.sh`. Cross-linking TLS/OpenSSL requires arm64 OpenSSL
  development libraries in the cross sysroot; when they are present,
  `tests/aarch64_native.sh` runs the TLS cases under QEMU too, and otherwise
  skips just those TLS cases.
- **Concurrency** defaults to one OS thread (`pthread`) per spawned task, not the
  planned M:N scheduler. An experimental, opt-in scheduler is available on both
  the C99 and native backends: `--scheduler=coop` (single-threaded cooperative
  executor with `--scheduler-seed=N` ready-queue ordering) and
  `--scheduler=workers` (`--workers=N`, default 2, range 1..256). Both use
  stackful contexts (`ucontext` on POSIX, Windows fibers via
  `CreateFiber`/`SwitchToFiber` on Windows), ready/join/channel wait queues,
  and a shared scheduler core in `compiler/backend/scheduler_runtime.hpp`.
  Scheduler modes cannot be combined with `--emit-asm`, `--legacy-c99`, `--lib`
  or `--shared`. Native x86-64 and AArch64 use the shared core for
  task/scope/channel operations. File/stdin reads/writes and TCP, UDP, and TLS
  connect/listen/accept/send/receive operations are still isolated through the
  C99 four-worker blocking pool; on native backends, a custom scheduler program
  that uses blocking I/O falls back to the C99 runtime until native blocking
  adapters land. `async fn` and prefix `await` are implemented without a separate
  task per await: `await f(args)` executes `f` on the current task (inline on the
  caller's stack under pthread, or on the current scheduler task under
  `--scheduler=coop` and `workers`), and `await task` joins an existing `Task`.
  A non-awaited call to an `async fn` returns a lazy `Task<T>` future; the
  function does not run until the future is awaited or joined, and an unused
  future is discarded without running. Stackless state-machine lowering,
  suspension points beyond blocking runtime operations, and the M:N work-stealing
  scheduler are not implemented. Native receive helpers use per-thread buffers
  from the companion C runtime (`rime --emit-native-runtime`) instead of
  process-global statics; concurrent native blocking I/O is covered by
  `tests/integration/native_io_threads.rime`. `tests/scheduler_conformance.sh`
  runs the same scheduler contract against both runtimes; in custom scheduler
  mode native non-blocking cases are required not to fall back to C99.
- **No LLVM/Cranelift release backend:** codegen is provided by the direct
  native GNU-as emitters (x86-64 and AArch64) and the MIR C99 backend;
  Cranelift/LLVM backends are not implemented.

## Tooling

- **LSP** covers diagnostics, document symbols, hover, definition, completion,
  references, prepareRename, rename, and semantic tokens
  (`textDocument/semanticTokens/full`). It indexes open documents plus
  `.rime` files under the nearest manifest root (or sibling files when no
  manifest exists), so references and rename follow both forward imports and
  reverse importers even when the importing file is not open. Local
  references/rename are scope-aware with shadowing; top-level symbols resolve
  across the indexed import graph. Completion offers keywords, built-in types,
  document and imported declarations, and member-method names. Incremental
  indexing and code actions/formatting are not implemented.
- **Debug info:** the C99 backend emits `#line` directives mapping generated C
  back to `.rime`, and Debug/Dev builds compile with `-g`; `--debug-info` adds
  `-g` to Release builds. Native x86-64 and AArch64 builds emit `.file` and
  `.loc` line tables, and `--debug-info` additionally emits DWARF 4 sections for
  ELF/Linux, Mach-O/macOS, and COFF/Windows with subprograms, named locals
  (`DW_OP_fbreg` locations), and base/opaque struct types while disabling
  native inlining and local register promotion for accurate scopes and values.
  `rime debug [file|dir]` builds a debug binary and launches `gdb` or `lldb`
  (or `--debugger <cmd>`/`RIME_DEBUGGER` with the program arguments after
  `--`); `rime profile [file|dir]` builds with `--profile`, runs it, and reports
  the generated `gmon.out` plus the kept profiling binary. `--profile` adds
  `-pg`, and `--reproducible` normalizes source paths and native object names so
  repeated builds across paths are byte-identical. `rime --version`/`rime version`
  and `rime doctor` report version, default backend, detected tools, cache, and
  registry configuration.
- **`rime doc`** resolves `use` imports and manifest path dependencies, documents
  the requested file plus its transitively imported modules, and de-duplicates
  files by canonical path. It does not document qualified type paths, since Rime
  type annotations import types by name.
- **`rime fmt`** uses the parsed AST to lay out block and declaration boundaries
  (one statement/field per line, proper block indentation) while preserving
  comments and literals, and validates the formatted output by parsing it and
  comparing the token stream before accepting it. Lines longer than 100 columns
  wrap at safe comma/operator token boundaries (commas, `&&`, `||`, `+`) and the
  result is checked to be idempotent.
- **`rime test`** writes a synthesized runner (`rime_test_<pid>.rime`) into the
  test file's directory (falling back to the temp directory).

## Diagnostics and error reporting

- Errors in imported modules are rendered against the combined source text;
  the line numbers are offset past the main file, with module marker comments
  identifying each file's start.
- Spans are 32-bit, so individual source files are effectively limited to
  4 GiB.

## Native x86-64 backend

The native backend (`--emit-asm`, and `rime build`/`rime run --native`,
`compiler/backend/x86_64_backend.cpp`) emits System V AMD64 GNU-as assembly for
Linux ELF and macOS Mach-O. It covers the C backend's language and runtime
surface, including dynamic containers (`Vec`, `Slice`, `String`,
`Map`, `Args`), TCP and TLS, and `cstr`/function-pointer constants and C ABI
aggregates:

- Supported: integer types, `bool`, `char`, `unit`; `str` values (locals,
  constants, copying, parameters, returns, arguments, printing and
  lexicographic `<`/`<=`/`>`/`>=`/`==`/`!=` comparisons via `memcmp`); floats
  (`f32`/`f64`) for constants, arithmetic, remainder (`%`), comparisons, unary
  negation, casts, parameters, returns, calls and printing;
  arithmetic/bitwise/comparison operators, casts (including same-type casts on
  handles, `str`, `cstr` and function pointers), compound assignment,
  `println`, control flow, direct and `extern "C"` calls (SysV register and
  stack arguments: six integer/str register slots, eight float register slots,
  overflow on the stack), and a `main` wrapper.
- Local aggregates: structs, enums, `Option` and `Result` with the same layout
  as the C backend, field/Option/Result/enum-payload projections, literals,
  enum tags, Option/Result constructors and checks, byte-exact aggregate
  copies between locals, width-correct field loads/stores, projected `str` and
  aggregate returns, unit-payload `Result` arguments and returns, and by-value
  aggregate arguments and returns classified per System V (aggregates up to
  16 bytes in INTEGER/SSE registers, larger ones on the stack with a hidden
  return pointer), and `inout` parameters (passed as a pointer in one integer
  register or stack slot).
- Regions: `region r { ... }` arenas with the C backend's chunk layout
  (`{void* head}`, 4096-byte minimum chunks, 16-byte alignment, native
  `.Lrime_arena_alloc`/`.Lrime_arena_free` assembly), `Ref<r, T>`
  locals/parameters, `r.alloc` (including `str`, enum constants and `None`),
  `p.read()`/`p.write()` (including enum and `None` constants), and `Drop` calls.
- Concurrency: `scope` values (`rime_scope`, 32 bytes), tasks, `Task.join`,
  bounded MPMC channels (`Channel<T>` with the C backend's 192-byte layout:
  ring buffer, `pthread_mutex_t` + two condition variables), `AtomicI64`
  (`new`/`load`/`store`/`add`/`free`), `ScopeSpawn` with per-site pthread
  trampolines and a native `.Lrime_*` runtime (`.Lrime_scope_register`,
  `.Lrime_task_join`, `.Lrime_scope_free`, `.Lrime_chan_new/send/recv/close/free`,
  `.Lrime_atomic_new`). Mirrors `mir_c99_backend.cpp`'s runtime exactly.
  Spawn arguments and returns, `Task.join` results, and channel values may be
  scalars, `str` or aggregates; aggregates use the same System V classification
  as ordinary calls (register class up to 16 bytes, stack spill when argument
  registers run out, hidden return pointer when larger than 16 bytes).
  `Vec`, `Map` and channels also accept aggregate elements, keys and values.
  The pthread handle, mutex, and condition layouts are verified by the native
  Linux, macOS, and Windows integration suites.
- Unsupported constructs fail with a codegen diagnostic instead of miscompiling
  (under `--native` build/run the driver falls back to C99 with a note; explicit
  `--emit-asm` reports the error). All 64 runnable integration programs compile natively
  with zero declines; known remaining declines are constructs the C99 backend
  also rejects (for example `unit` and unit-only struct fields).
  Printing an aggregate (`Option`, `Result`, struct) with `println` fails with
  `E0604` guidance instead of miscompiled C.
- Nested and projected aggregate values: struct literals with aggregate fields,
  enum payloads, `Option`/`Result` constructors with aggregate values,
  aggregate call arguments coming from place projections (e.g.
  `ref.read().field`), projected `str` and aggregate returns (e.g. returning a
  struct field), and printing `str`, enum tags, `cstr`, function pointers and
  pointer-like handles are supported. All six working examples in `examples/`
  match the C backend through the native path.
- Driver integration: `rime build`/`rime run --native` emits x86-64 assembly and
  links it with the small companion C runtime (`rime --emit-native-runtime`)
  that provides per-thread receive buffers. `--emit-asm` prints only the
  assembly; manual assembly/link commands must also compile that runtime source
  and link with `-pthread`. When the native backend declines a construct in
  `--native` build/run mode it automatically falls back to the C99 backend with
  a note on stderr (explicit `--emit-asm` still reports the codegen error).
  `--native` cannot be combined with `--legacy-c99`, `--lib` or `--shared`.
- Shared build cache: ordinary `rime build`/`rime run` (not library builds,
  not `--legacy-c99`) use one content-addressed binary cache shared across all
  projects at `RIME_CACHE_DIR`, else `$XDG_CACHE_HOME/rime`, else
  `~/.cache/rime`. Entries are keyed by source, imported module contents,
  profile, C compiler, native flag, link libraries and a compiler-binary
  fingerprint. The cache has a hard size limit of `RIME_CACHE_LIMIT_MB`
  (default 200 MB); after each store the least-recently-used entries are
  deleted until the cache fits. Cache hits are skipped under `--stats` so
  measurements always compile.
  Measured on this container (7 runs, indicative): `rime run
  tests/integration/arith_control.rime` median 31.00 ms with `--native` vs
  57.98 ms with the C99 path.
- Verified by differential tests against the C backend in `tests/run_tests.sh`
  (`hello`, `arith_control`, `adts_match`, `structs_enums`, `generics_traits`,
  `option_result_try`, `modules_stdlib`, `ownership_disjoint`, `regions_drop`,
  `channel_atomic`, `scope_spawn`, floats, `str` values/equality/calls, stack
  arguments, struct arguments and returns, large aggregate arguments and
  returns, aggregate spawn/join/channel/vec/map payloads, `inout`, float and
  str aggregate fields, projected returns, region constant allocation/write,
  enum/cstr/function-pointer/handle printing, unit `Result` ABI and identity
  casts, plus driver-level checks for `rime run --native` and `rime build
  --native`). On Linux x86-64, macOS x86-64, and Windows x86-64 (MSYS2), all 64 runnable
  `tests/integration/*.rime` programs compile natively with zero declines and
  match the C backend through both `--emit-asm` and `rime run --native`.

## Native AArch64 backend

The `AArch64Backend` (`compiler/backend/aarch64_backend.cpp`,
`aarch64_emitter.cpp`, `aarch64_codegen.cpp`, `aarch64_runtime.cpp`) emits
GNU-as AAPCS64 assembly for Linux ELF and macOS Mach-O (via
`target_os` and `compiler/backend/native_target.cpp`). It is the default Debug
backend on Linux aarch64 and macOS arm64 hosts, is available on Linux via
`--native --arch aarch64` (use `--cc aarch64-linux-gnu-gcc` to cross-build),
and via `--emit-asm --arch aarch64 --os linux|macos`.

- Full integration parity: all 64 runnable `tests/integration/*.rime` programs
  compile natively with zero declines and match C99 stdout and exit codes.
  Coverage includes scalars, `str`, floats, structs, enums, `Option`/`Result`,
  projections, `inout`, regions with allocation/free, `Drop` and container
  element destructors, structured concurrency (scopes, tasks/join, bounded
  channels, atomics), dynamic `String`/`Vec`/`Slice`/`Map`, files and stdin,
  TCP sockets, OpenSSL TLS, `extern "C"` calls, and function pointers.
- External calls support more than 8 GP or 8 FP argument registers (overflow
  arguments on the stack), external aggregate arguments and returns larger
  than 16 bytes (passed by reference), homogeneous floating-point aggregates
  (HFAs) in FP registers, and extern `str` arguments and returns.
- Remaining declines use an `aarch64 native backend:` diagnostic and automatic
  fallback to C99 (for example, `main` parameters other than none or `Args`).
- Coverage is verified on Linux x86-64 with `aarch64-linux-gnu-gcc` +
  `qemu-aarch64` via `tests/aarch64_native.sh`, natively on Linux arm64 by the
  CI `native-aarch64` job on `ubuntu-24.04-arm`, and natively on macOS arm64 by
  the CI `native-macos` job (`tests/macos_native.sh`). The TLS cases are skipped
  only when OpenSSL development libraries are unavailable.

## Platform and environment

- The full test suite and native x86-64/AArch64 backends are tested on
  Linux/x86-64 (Debian 13), Linux arm64 (`native-aarch64` CI job), macOS
  arm64, and macOS x86-64 (`native-macos` CI jobs). Native x86-64 is also
  tested on Windows x86-64 under MSYS2 (the `native-windows` CI job). The
  compiler builds and the portable C99 path are tested in CI on Linux x86-64,
  Linux arm64, macOS arm64 and Windows x86-64 (MSYS2), via
  `tests/c99_platform.sh`. The compiler relies on POSIX headers (`unistd.h`,
  `sys/resource.h`), `pthread`, and GCC-style `__atomic_*` builtins; native
  Windows outside an MSYS2 environment is not supported. Native x86-64 and
  AArch64 backends and their default Debug selection cover Linux x86-64, Linux
  aarch64, macOS x86-64, macOS arm64, Windows x86-64 (MSYS2), and Windows
  aarch64. Windows AArch64 native assembly output (COFF) is covered by
  `tests/windows_cross.sh` and cross-assembles with clang; Windows native
  execution is tested in CI only on x86-64 under MSYS2. Other hosts default
  to the portable C99 backend. macOS native assembly uses Mach-O symbol/section
  rewriting (including Darwin arm64 variadic stack arguments and Darwin
  address-info layout); Windows native assembly uses COFF output, Win64/AAPCS64
  ABI handling, resolves MSYS stdio streams through `__getreent`, and uses the
  MSYS2 pthread implementation.
- No bare-metal benchmarks exist. Numbers in `BENCHMARKS.md` were measured in a
  virtualized 2-CPU container and are indicative only.
- Release binaries for Linux x86-64, Linux arm64, macOS arm64, macOS x86-64,
  and Windows x86-64 (MSYS2) are built and uploaded as workflow artifacts on
  every CI run (`release-build` in `.github/workflows/ci.yml`), with per-file
  SHA-256 files. A GitHub Release with a combined `SHA256SUMS` and
  build-provenance attestations is published on `v*` tags, or manually by
  dispatching the workflow with a `release_tag` input; verify with
  `gh attestation verify <artifact> --repo EmperorMK/rime`. Optional GPG
  signing of `SHA256SUMS` runs when `RIME_GPG_PRIVATE_KEY` (and optionally
  `RIME_GPG_PASSPHRASE`, `RIME_GPG_KEY_ID`) is configured, producing
  `SHA256SUMS.asc`. `tools/verify_release.sh <dir>` verifies checksums,
  optional signatures, and attestations. `--reproducible` builds are verified
  across source paths by `tests/reproducible_build.sh`.
- The bootstrap `--legacy-c99` emitter does not support built-in str method calls (out-of-range function index); the supported C99 path is the MIR backend, reached via the native fallback.

## Performance

- Build time is dominated by the host C compiler invoked by the bootstrap
  backend, not by Rime's own frontend.
- On `collatz`, Rime (like gcc-compiled C) is about 2x slower than LLVM-backed
  Rust/Zig; this is inherited from gcc codegen.
