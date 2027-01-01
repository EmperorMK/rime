# Standard Library Directory

Status: **Phase 8 — Done** (2026-12-23) (implemented modules are listed below; the rest of the planned layout is still reserved)

Implemented modules (loaded with `use <path>`; see `compiler/semantic/modules.cpp`):
- `core/assert.rime` — `assert(bool)`, `assert_eq_i64(i64, i64)`, `assert_eq_bool(bool, bool)`, `assert_eq_str(str, str)`, `assert_ne_i64(i64, i64)`, `assert_ne_bool(bool, bool)`; aborts via C `exit(1)` with a message on failure. `assert_eq_str` compares string contents (`str ==`/`!=` lowers to `rime_str_eq`), not pointers.
- `alloc/arena.rime` — region-backed helpers over `region`/`r.alloc`: `alloc_i64(i64)`, `alloc_sum(i64, i64)`, `alloc_roundtrip(i64, i64)`.
- `alloc/string.rime` — safe helpers over the built-in growable `String`: `concat(str, str) -> String`, `join3(str, str, str) -> String`, `repeat(str, i64) -> String`, `from_i64(i64) -> String`.
- `alloc/vec.rime` — generic helpers over the built-in `Vec<T>`/`Slice<T>` handles: `extend(v, items)`, `from_slice(items) -> Vec<T>`, `with_capacity(cap) -> Vec<T>`.
- `std/io.rime` — typed print wrappers (`print_i64`, `print_bool`, `print_str`, `print_f64`, `print_newline`), inline variants (`print_i64_inline`, `print_bool_inline`, `print_str_inline`, `print_f64_inline`), and stdin helpers (`stdin_read_line() -> str?`, `stdin_read_line_or_empty() -> str`, `stdin_read_i64() -> i64?`, `stdin_read_all() -> str`).
- `std/json.rime` — non-owning JSON parser and helpers: `json_parse`, `json_valid`, `json_object_field`, `json_object_len`, `json_array_len`, `json_array_at`, `json_string`, `json_bool`, `json_i64`, `json_unescape`, `json_escape`, `json_quote`, `json_encode`.
- `std/http.rime` — HTTP/1.1 over `TcpStream`/`TcpListener`: client helpers `http_get`, `http_request`, `http_build_request`, `http_get_keepalive`, `http_keepalive_request`, `https_get`, `https_request`, `https_get_insecure`, `https_request_insecure`; response reading/parsing `http_response_complete`, `http_read_response`, `http_read_response_buffered`, `http_message_end`, `http_has_framing`, `http_take_message`, `http_parse`, `http_header`, `http_body`, `http_is_chunked`, `http_chunked_body_complete`, `http_chunked_body_end`, `http_chunked_decode_body`, `http_decoded_body`, `http_hex_size`; request parsing `http_parse_request`, `http_read_request`, `http_read_request_buffered`, `http_request_method`, `http_request_target`, `http_request_path`, `http_request_query`, `http_request_version`, `http_content_length`; and server helpers `http_response`, `http_response_headers`, `http_response_keepalive_headers`, `http_response_chunked`, `http_reason`, `http_send_response`, `http_send_response_keepalive`, `http_send_response_chunked`, `http_serve_once`, `http_serve_keepalive`, `http_serve_pipelined`.
- `std/fs.rime` — safe file IO helpers over the built-in `File` handle: `read_file(path) -> str?`, `read_file_or(path, fallback) -> str`, `read_file_or_empty(path) -> str`, `write_file(path, contents) -> bool`, `append_file(path, contents) -> bool`, `copy_file(src, dst) -> bool`, `exists(path) -> bool`, `create_dir(path) -> bool`, `remove_dir(path) -> bool`, `remove_file(path) -> bool`, `rename_path(old_path, new_path) -> bool`, `file_size(path) -> i64`, plus `SEEK_SET`/`SEEK_CUR`/`SEEK_END` constants for the built-in `File.seek(offset, whence) -> i64` and `File.tell() -> i64`.
- `std/time.rime` — libc/UTC time helpers: `unix_seconds() -> i64`, `sleep_ms(ms: i64) -> i32`, `is_leap_year(year: i64) -> bool`, `utc_from_unix(seconds: i64) -> UtcTime`, `unix_from_utc(year, month, day, hour, minute, second) -> i64`; `UtcTime` carries `year`, `month`, `day`, `hour`, `minute`, `second`.
- `std/env.rime` — environment helpers: `env_get(name) -> str`, `env_or(name, fallback) -> str`, `env_is_set(name) -> bool`, `env_set(name, value) -> bool`, `env_unset(name) -> bool`.
- `std/process.rime` — libc process helpers: `run_shell(command) -> i32`, `process_id() -> i32`.
- `std/path.rime` — POSIX-style string path helpers: `is_absolute`, `basename`, `dirname`, `extension`, `stem`, `join(dir, name) -> String`.
- `std/random.rime` — libc `rand`/`srand` helpers: `seed_current()`, `seed(value)`, `next_i64() -> i64`, `next_below(limit) -> i64`.
- `std/math.rime` — `abs_i64`, `min_i64`, `max_i64`, `clamp_i64`, `sign_i64`, `gcd_i64`, `pow_i64`, `abs_f64`.
- `std/string.rime` — `length(str) -> i64`, `is_empty(str) -> bool`, `equals_literal(str, str) -> bool` (calls C `strlen` through `extern "C"`), plus wrappers `trim`, `contains`, `starts_with`, `ends_with`, `find`, `rfind`, `slice`, and `parse_i64_or`. The built-in `str` type also has `len()`, `is_empty()`, `rfind(needle) -> i64?`, and `contains(needle) -> bool` methods.

Usage:
```rime
use std.math.{abs_i64, gcd_i64}
use std.string.length

pub fn main() -> i32 {
    println(gcd_i64(abs_i64(-48), 18))
    println(length("rime"))
    return 0
}
```

Module resolution: for an importing file in directory `D`, the compiler searches `D` and each parent directory for `<path>.rime` and `<dir>/stdlib/<path>.rime` (local modules shadow the standard library). Manifests can declare path dependencies (`name = { path = "../dep" }`) and registry dependencies with semver constraints (`name = { version = "^1.2.0" }`) under `[dependencies]`, resolved transitively from a local registry directory or a static HTTP(S) registry (`RIME_REGISTRY`); `rime.lock` pins registry versions and checksums. `rime publish [dir] --registry <dir|url>` publishes packages to local or authenticated HTTP(S) registries (`RIME_REGISTRY_TOKEN`/`--token`), and `tools/registry_server.py` provides a reference authenticated registry server. A dependency name is a top-level module prefix (`use helper`, `use helper.math`).

Planned strict separation (still to implement):
- `core/` — Allocator-free, OS-free primitives (`Option`, `Result`, slices, atomics, numerics, traits, `Pool` interfaces).
- `alloc/` — Explicit allocator/region interfaces, arenas, collections (`Vec`, `Map`, `String`, `Shared`).
- `std/` — Filesystem, networking, HTTP, JSON, serialization, crypto, sync, concurrency, time, math, randomness, OS/process, compression, testing.

Known limitations: the resolver scopes functions, constants, structs, and enums per module; two modules can export the same name and calls can be qualified as `module.fn(...)` (unqualified duplicate imports report `E0605`). Type annotations import types by name, and `rime fmt` wraps lines longer than 100 columns at safe token boundaries.
