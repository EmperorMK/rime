#!/usr/bin/env bash
set -euo pipefail

RIME="./build/rime"
RIME_SAN="./build/rime-san"
PASS=0
FAIL=0

# Keep the shared cross-project build cache hermetic for the test run.
CACHE_TMP="$(mktemp -d /tmp/rime_cache_XXXXXX)"
export RIME_CACHE_DIR="$CACHE_TMP"
trap 'rm -rf "$CACHE_TMP"' EXIT

pass() {
    echo "  PASS: $1"
    PASS=$((PASS + 1))
}

fail() {
    echo "  FAIL: $1"
    FAIL=$((FAIL + 1))
}

run_integration() {
    local name="$1"
    local file="$2"
    local expected="$3"
    local bin="$4"
    local out
    if ! out="$("$bin" run "$file" 2>&1)"; then
        fail "$name ($bin) exited non-zero: $out"
        return
    fi
    if [[ "$out" == "$expected" ]]; then
        pass "$name ($bin)"
    else
        fail "$name ($bin) expected [$expected], got [$out]"
    fi
}

run_negative() {
    local name="$1"
    local file="$2"
    local expected_code="$3"
    local bin="$4"
    local out
    set +e
    out="$("$bin" check "$file" 2>&1)"
    local rc=$?
    set -e
    if [[ "$rc" -eq 0 ]]; then
        fail "$name ($bin) unexpectedly succeeded"
        return
    fi
    if [[ "$out" == *"$expected_code"* ]]; then
        pass "$name ($bin -> $expected_code)"
    else
        fail "$name ($bin) expected code $expected_code, got: $out"
    fi
}

echo "=== Integration tests (build/rime) ==="
run_integration "hello"             tests/integration/hello.rime             "hello from rime"               "$RIME"
run_integration "arith_control"     tests/integration/arith_control.rime     $'55\n120\n4\n1.5\n1.5\n-1.5\n209\n3\n5\n0\n0\n16\n2\n20\n3'                   "$RIME"
TMP_ARR="$(mktemp -d /tmp/rime_arr_XXXXXX)"
cat > "$TMP_ARR/oob.rime" <<'EOF'
pub fn main() -> i32 {
    let a: [i64; 3] = [1, 2, 3]
    let i: i64 = 3
    println(a[i])
    return 0
}
EOF
set +e
"$RIME" run "$TMP_ARR/oob.rime" --no-native >/dev/null 2>&1
ARR_OOB_C99=$?
"$RIME" run "$TMP_ARR/oob.rime" --native >/dev/null 2>&1
ARR_OOB_NATIVE=$?
set -e
if [ "$ARR_OOB_C99" -ne 0 ] && [ "$ARR_OOB_NATIVE" -ne 0 ]; then
    pass "fixed array bounds check aborts (C99 and native)"
else
    fail "fixed array bounds check aborts (C99 rc=$ARR_OOB_C99, native rc=$ARR_OOB_NATIVE)"
fi
cat > "$TMP_ARR/mismatch.rime" <<'EOF'
pub fn main() -> i32 {
    let a: [i64; 2] = [1, 2, 3]
    return 0
}
EOF
MISMATCH_OUT="$("$RIME" check "$TMP_ARR/mismatch.rime" 2>&1 || true)"
if [[ "$MISMATCH_OUT" != *"E0220"* ]]; then
    fail "fixed array literal length mismatch diagnostic"
else
    pass "fixed array literal length mismatch diagnostic"
fi
rm -rf "$TMP_ARR"
run_integration "structs_enums"     tests/integration/structs_enums.rime     $'10\n3\n1'                     "$RIME"
run_integration "adts_match"        tests/integration/adts_match.rime        $'0\n25\n12\nsmall\nmedium\nlarge' "$RIME"
run_integration "option_result_try" tests/integration/option_result_try.rime $'5\n-1\n6\n-9'                 "$RIME"
run_integration "generics_traits"   tests/integration/generics_traits.rime   $'7\ntrue\n42\n2.5\n9\n18'      "$RIME"
run_integration "comptime"           tests/integration/comptime.rime           $'55\n55'                       "$RIME"
run_integration "regions_drop"       tests/integration/regions_drop.rime       $'21\n1\n2\n3\n2\n3\n200\n100\n7' "$RIME"
run_integration "ownership_disjoint" tests/integration/ownership_disjoint.rime $'9\n1\n42\n99\n7\n22\n12'      "$RIME"
run_integration "mir_opt"            tests/integration/mir_opt.rime            $'42\n2\n1'                    "$RIME"
run_integration "handle_alias_ok"      tests/integration/handle_alias_ok.rime      $'1\n1'                         "$RIME"
run_integration "scope_spawn"        tests/integration/scope_spawn.rime        $'45150\n33\n77\nfalse\ntrue'  "$RIME"
run_integration "channel_atomic"     tests/integration/channel_atomic.rime     $'210\n4000'                    "$RIME"
run_integration "async_await"        tests/integration/async_await.rime        $'42\n20\nasync unit\n42\n7\n33'  "$RIME"
run_integration "lazy_async"         tests/integration/lazy_async.rime         $'made\n2\n20\n1\n10\ndone' "$RIME"
run_integration "native_io_threads"  tests/integration/native_io_threads.rime  $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "modules_stdlib"     tests/integration/modules_stdlib.rime     $'10\n3\n9\n8\ntrue\nfalse\n10\n15\n1024' "$RIME"
run_integration "pkg_visibility"      tests/integration/pkg_vis_use.rime        $'10' "$RIME"
run_integration "mod_private_scope"   tests/integration/mod_priv_scope.rime     $'21\n7' "$RIME"
run_negative "cross_mod_private_call" tests/negative/cross_mod_call.rime        "E0232" "$RIME"
run_integration "const_chain"         tests/integration/const_chain.rime        $'42' "$RIME"
run_integration "mod_private_const"   tests/integration/mod_priv_const.rime     $'42\n84\n7' "$RIME"
run_negative "cross_mod_private_const" tests/negative/cross_mod_const.rime      "E0240" "$RIME"
run_integration "mod_namespace"      tests/integration/mod_ns_main.rime        $'a\nb\n11\n22\n1\n2' "$RIME"
run_negative "ambiguous_module_fn"   tests/negative/ambiguous_module_fn.rime "E0605" "$RIME"
run_integration "extern_c"           tests/integration/extern_c.rime           $'7\n4\n5'                     "$RIME"
RIME_CSTR_TEST=hello run_integration "extern_cstr"      tests/integration/extern_cstr.rime      $'4\n5\nhello\nhello'            "$RIME"
run_integration "extern_callback"    tests/integration/extern_callback.rime    $'hi\nbye'                  "$RIME"
run_integration "extern_struct"      tests/integration/extern_struct.rime      $'2\n1\n3\n5\n2\ntrue\ntrue' "$RIME"
run_integration "cli_args"           tests/integration/cli_args.rime            $'1\nnone\nnone\nnone'          "$RIME"
run_integration "file_io"            tests/integration/file_io.rime             $'true\nalpha\nbeta\ntrue\ntrue\nalpha\nbeta\ngamma\nnone\nfalse\ntrue\none\ntwo\n\nthree\nfalse\nfalse\nnone\nnone\none\ntwo\n\nthree\nnone' "$RIME"
run_integration "string_dynamic"     tests/integration/string_dynamic.rime      $'0\ntrue\ntrue\n40\nfalse\ntrue\n44\n0\ntrue\ntrue\nhello, rime!\n12\nabc\nfoobar\nababababab\n10\n0\nstable\noptional' "$RIME"
run_integration "match_cleanup"      tests/integration/match_cleanup.rime      $'chosen\ntrue\ntrue\nother' "$RIME"
run_integration "string_methods"    tests/integration/string_methods.rime       $'hello world\ntrue\ntrue\ntrue\n8\n9\n42' "$RIME"
run_integration "str_slice"          tests/integration/str_slice.rime          $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "str_find"           tests/integration/str_find.rime           $'true\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "str_methods"        tests/integration/str_methods.rime        $'true\ntrue\ntrue\ntrue\nfalse\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "str_prefix"         tests/integration/str_prefix.rime         $'true\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse' "$RIME"
run_integration "str_trim_parse"     tests/integration/str_trim_parse.rime     $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "http_parse"         tests/integration/http_parse.rime         $'true\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "json_parse"         tests/integration/json_parse.rime         $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\nfalse\nfalse\nfalse\nfalse' "$RIME"
run_integration "json_unescape"      tests/integration/json_unescape.rime      $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "json_array"        tests/integration/json_array.rime         $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME"
run_integration "json_build"        tests/integration/json_build.rime         $'0\n42\n-42\n1000000\ntrue\ntrue\ntrue\n4\ntrue\n-7\ntrue\ntrue\nx\ntrue\ntrue\ntrue\ntrue\n0' "$RIME"
run_integration "http_server"       tests/integration/http_server.rime        $'true\ntrue\ntrue\ntrue\nGET\n/hello?name=rime\n/hello\nname=rime\nHTTP/1.1\nyes\nnone\nlocalhost\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nhello, rime\ntrue\ntrue\ntrue\ntrue\ntrue\nping\ntrue\ntrue\ntrue\ntrue\nfalse' "$RIME"
run_integration "http_keepalive"    tests/integration/http_keepalive.rime    $'true\ntrue\ntrue\nGET\n/one\ntrue\ntrue\ntrue\none\ntrue\ntrue\n/two\ntrue\ntrue\ntwo\ntrue\nfalse\ntrue\n1\nhelper\ntrue\nfalse' "$RIME"
run_integration "http_pipeline"     tests/integration/http_pipeline.rime     $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n3\ntrue\n/one\n/two\n/three\ntrue\ntrue\ntrue\n2\nok\nok\ntrue\nfalse' "$RIME"
RIME_OS_TEST_ENV=from-env run_integration "stdlib_os" tests/integration/stdlib_os.rime $'true\n0\n0\n0\nfrom-env\nfrom-env\ntrue\nfallback2\nfalse\ntrue\ntrue\ntrue\nalpha\nbeta\ntrue\nfalse\ntrue\nalpha\nbeta\ntrue\nfalse\nfalse' "$RIME"
run_integration "stdlib_breadth" tests/integration/stdlib_breadth.rime $'true\nfalse\ntrue\n1970\n1\n1\n0\n0\n0\n2023\n11\n14\n22\n13\n20\n2000\n2\n29\n951782400\n1700000000\n-1\ntrue\nfrom-rime\nfrom-rime\ntrue\ntrue\nfalse\ntrue\nhello\ntrue\ntrue\ntrue\n6\n-1\n3\n-1\nbcd\n42\n77\ntrue\nfalse\nfile.txt\n/a/b\ntxt\nfile\n/a/b/c.txt\n/a/b/c.txt\ntrue\ntrue\ninline-7\ntrue\nfalse\ntrue\ntrue\ntrue\n-1\n-1\n0\n6\nbeta\n11\n11\ngamma\n17\n18\n17\n-1\ntrue\nalpha\nbeta\ngamma\nfallback\n0\ntrue\ntrue\ntrue\nfalse\n0\ntrue' "$RIME"
STD_IO_OUT="$(printf 'first\nsecond\nthird\nremaining' | "$RIME" run tests/integration/std_io.rime 2>&1)"
[[ "$STD_IO_OUT" == $'alpha\n\nfirst\nsecond\nthird\nremaining' ]] \
    && pass "std io helpers" || fail "std io helpers got [$STD_IO_OUT]"
STD_IO_SAN_OUT="$(printf 'first\nsecond\nthird\nremaining' | "$RIME_SAN" run tests/integration/std_io.rime 2>&1)"
[[ "$STD_IO_SAN_OUT" == $'alpha\n\nfirst\nsecond\nthird\nremaining' ]] \
    && pass "std io helpers (sanitizer)" || fail "std io helpers (sanitizer) got [$STD_IO_SAN_OUT]"
run_integration "vec_dynamic"        tests/integration/vec_dynamic.rime         $'0\n2\ntrue\n10\ntrue\nfalse\n2\n0\nnone\ntrue\n100\nfalse\n81\n9\n9\nfalse\n100\n2\n1\n0\ntrue\nnone\n0\ntrue' "$RIME"
run_integration "slice_lifetime"     tests/integration/slice_lifetime.rime      $'3\n20\n4\n20\n40\n10\n0' "$RIME"
run_integration "vec_stdlib"         tests/integration/vec_stdlib.rime          $'2\ntrue\n2\n8' "$RIME"
run_integration "vec_core"           tests/integration/vec_core.rime            $'0\n2\ntrue\n3\ntrue\n5\n7\n2\n0\ntrue' "$RIME"
run_integration "vec_index"          tests/integration/vec_index.rime           $'10\n30\nworld\n60' "$RIME"
run_integration "for_loop"           tests/integration/for_loop.rime            $'60\n10\n3600\n10\n0\n3\n9\n8\n3\n0\n63\n6\n14\n13\n3\n4\n22' "$RIME"
run_integration "map_basic"          tests/integration/map_basic.rime           $'0\ntrue\n2\ntrue\nfalse\n11\n-1\ntrue\nfalse\n1\n0\ntrue\n2\n3\ntrue\nfalse' "$RIME"
run_integration "container_drop"     tests/integration/container_drop.rime      $'2\n1\n2\n3\n4\n0\n5\n6\ntrue\n99\nfalse\n8\n7\n10\n11\ntrue\n13\n0\n14' "$RIME"
run_integration "map_stdlib"         tests/integration/map_stdlib.rime          $'1\n2\n-1' "$RIME"
run_integration "map_keys"           tests/integration/map_keys.rime            $'3\n6\n60\n3\n2\n0\n9\n2' "$RIME"
run_integration "tcp_self"           tests/integration/tcp_self.rime            $'true\ntrue\ntrue\ntrue\n4\nping\npong\nfalse' "$RIME"
run_integration "udp_self"           tests/integration/udp_self.rime            $'true\ntrue\ntrue\n4\nping\ntrue\n4\npong\ntrue\n5\npong2\n0\n0\nfalse' "$RIME"

# TCP echo test: starts a local echo server on a fixed loopback port.
if command -v python3 >/dev/null 2>&1; then
    python3 -u -c '
import socket
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", 43117))
s.listen(1)
c, _ = s.accept()
while True:
    d = c.recv(1024)
    if not d: break
    c.sendall(d)
c.close()
s.close()
' >/dev/null 2>&1 &
    TCP_SERVER_PID=$!
    sleep 0.5
    TCP_OUT=$("$RIME" run tests/integration/tcp_echo.rime 2>&1) || true
    kill "$TCP_SERVER_PID" 2>/dev/null || true
    wait "$TCP_SERVER_PID" 2>/dev/null || true
    if [ "$TCP_OUT" = "$(printf 'true\n5\nhello\nfalse')" ]; then
        pass "tcp echo"
    else
        fail "tcp echo got [$TCP_OUT]"
    fi
else
    echo "  SKIP: tcp echo (python3 not available for the echo server)"
fi

# TLS test: starts an OpenSSL s_server on a fixed loopback port.
if command -v openssl >/dev/null 2>&1; then
    TLS_DIR="$(mktemp -d /tmp/rime_tls_XXXXXX)"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$TLS_DIR/k.pem" \
        -out "$TLS_DIR/c.pem" -days 1 -subj /CN=localhost >/dev/null 2>&1
    openssl s_server -quiet -accept 43123 -cert "$TLS_DIR/c.pem" -key "$TLS_DIR/k.pem" \
        -www >/dev/null 2>&1 &
    TLS_SERVER_PID=$!
    TLS_READY=0
    for _ in $(seq 1 50); do
        if (exec 3<>/dev/tcp/127.0.0.1/43123) 2>/dev/null; then TLS_READY=1; break; fi
        sleep 0.1
    done
    if [ "$TLS_READY" = 1 ]; then
        TLS_OUT=$("$RIME" run tests/integration/tls_self.rime 2>&1) || true
        kill "$TLS_SERVER_PID" 2>/dev/null || true
        wait "$TLS_SERVER_PID" 2>/dev/null || true
        if [ "$TLS_OUT" = "$(printf 'true\ntrue\ntrue\nfalse')" ]; then
            pass "tls self"
        else
            fail "tls self got [$TLS_OUT]"
        fi
    else
        kill "$TLS_SERVER_PID" 2>/dev/null || true
        wait "$TLS_SERVER_PID" 2>/dev/null || true
        fail "tls self (server did not start)"
    fi
    rm -rf "$TLS_DIR"
else
    echo "  SKIP: tls self (openssl not available)"
fi

# HTTPS test: OpenSSL s_server on a fixed loopback port, driven through the
# std.http HTTPS wrappers (insecure variant, self-signed cert).
if command -v openssl >/dev/null 2>&1; then
    HTTPS_DIR="$(mktemp -d /tmp/rime_https_XXXXXX)"
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$HTTPS_DIR/k.pem" \
        -out "$HTTPS_DIR/c.pem" -days 1 -subj /CN=localhost >/dev/null 2>&1
    openssl s_server -quiet -accept 43124 -cert "$HTTPS_DIR/c.pem" -key "$HTTPS_DIR/k.pem" \
        -www >/dev/null 2>&1 &
    HTTPS_SERVER_PID=$!
    HTTPS_READY=0
    for _ in $(seq 1 50); do
        if (exec 3<>/dev/tcp/127.0.0.1/43124) 2>/dev/null; then HTTPS_READY=1; break; fi
        sleep 0.1
    done
    if [ "$HTTPS_READY" = 1 ]; then
        HTTPS_OUT=$("$RIME" run tests/integration/https_self.rime 2>&1) || true
        kill "$HTTPS_SERVER_PID" 2>/dev/null || true
        wait "$HTTPS_SERVER_PID" 2>/dev/null || true
        if [ "$HTTPS_OUT" = "$(printf 'true\ntrue\ntrue\ntrue')" ]; then
            pass "https self"
        else
            fail "https self got [$HTTPS_OUT]"
        fi
    else
        kill "$HTTPS_SERVER_PID" 2>/dev/null || true
        wait "$HTTPS_SERVER_PID" 2>/dev/null || true
        fail "https self (server did not start)"
    fi
    rm -rf "$HTTPS_DIR"
else
    echo "  SKIP: https self (openssl not available)"
fi

# TLS server test: self-contained listener using tls_listen and a TLS client.
if command -v openssl >/dev/null 2>&1; then
    TLS_SERVER_EXPECTED=$'0\ntrue\ntrue\nserver recv:\nping\ntrue\ntrue\nclient recv:\npong\ntrue\nfalse'
    TLS_SERVER_OUT=$("$RIME" run tests/integration/tls_server.rime 2>&1) || true
    if [ "$TLS_SERVER_OUT" = "$TLS_SERVER_EXPECTED" ]; then
        pass "tls server"
    else
        fail "tls server got [$TLS_SERVER_OUT]"
    fi
else
    echo "  SKIP: tls server (openssl not available)"
fi

# HTTP GET test: starts a one-shot server with a fixed response.
if command -v python3 >/dev/null 2>&1; then
    python3 -u -c '
import socket
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", 43119))
s.listen(1)
c, _ = s.accept()
c.recv(4096)
c.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello")
c.close()
s.close()
' >/dev/null 2>&1 &
    HTTP_SERVER_PID=$!
    sleep 0.5
    HTTP_OUT=$("$RIME" run tests/integration/http_get.rime 2>&1) || true
    kill "$HTTP_SERVER_PID" 2>/dev/null || true
    wait "$HTTP_SERVER_PID" 2>/dev/null || true
    HTTP_EXPECTED=$'HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello'
    if [ "$HTTP_OUT" = "$HTTP_EXPECTED" ]; then
        pass "http get"
    else
        fail "http get got [$HTTP_OUT]"
    fi
else
    echo "  SKIP: http get (python3 not available for the server)"
fi

echo "=== Integration tests (build/rime-san ASan+UBSan) ==="
run_integration "hello"              tests/integration/hello.rime              "hello from rime"               "$RIME_SAN"
run_integration "arith_control"      tests/integration/arith_control.rime      $'55\n120\n4\n1.5\n1.5\n-1.5\n209\n3\n5\n0\n0\n16\n2\n20\n3'                   "$RIME_SAN"
run_integration "structs_enums"      tests/integration/structs_enums.rime      $'10\n3\n1'                     "$RIME_SAN"
run_integration "adts_match"         tests/integration/adts_match.rime         $'0\n25\n12\nsmall\nmedium\nlarge' "$RIME_SAN"
run_integration "option_result_try"  tests/integration/option_result_try.rime  $'5\n-1\n6\n-9'                 "$RIME_SAN"
run_integration "generics_traits"    tests/integration/generics_traits.rime    $'7\ntrue\n42\n2.5\n9\n18'      "$RIME_SAN"
run_integration "comptime"           tests/integration/comptime.rime           $'55\n55'                       "$RIME_SAN"
run_integration "regions_drop"       tests/integration/regions_drop.rime       $'21\n1\n2\n3\n2\n3\n200\n100\n7' "$RIME_SAN"
run_integration "ownership_disjoint" tests/integration/ownership_disjoint.rime $'9\n1\n42\n99\n7\n22\n12'      "$RIME_SAN"
run_integration "mir_opt"            tests/integration/mir_opt.rime            $'42\n2\n1'                    "$RIME_SAN"
run_integration "scope_spawn"        tests/integration/scope_spawn.rime        $'45150\n33\n77\nfalse\ntrue'  "$RIME_SAN"
run_integration "channel_atomic"     tests/integration/channel_atomic.rime     $'210\n4000'                    "$RIME_SAN"
run_integration "async_await"        tests/integration/async_await.rime        $'42\n20\nasync unit\n42\n7\n33'  "$RIME_SAN"
run_integration "modules_stdlib"     tests/integration/modules_stdlib.rime     $'10\n3\n9\n8\ntrue\nfalse\n10\n15\n1024' "$RIME_SAN"
run_integration "extern_c"           tests/integration/extern_c.rime           $'7\n4\n5'                     "$RIME_SAN"
RIME_CSTR_TEST=hello run_integration "extern_cstr"      tests/integration/extern_cstr.rime      $'4\n5\nhello\nhello'            "$RIME_SAN"
run_integration "extern_callback"    tests/integration/extern_callback.rime    $'hi\nbye'                  "$RIME_SAN"
run_integration "extern_struct"      tests/integration/extern_struct.rime      $'2\n1\n3\n5\n2\ntrue\ntrue' "$RIME_SAN"
run_integration "cli_args"           tests/integration/cli_args.rime            $'1\nnone\nnone\nnone'          "$RIME_SAN"
run_integration "file_io"            tests/integration/file_io.rime             $'true\nalpha\nbeta\ntrue\ntrue\nalpha\nbeta\ngamma\nnone\nfalse\ntrue\none\ntwo\n\nthree\nfalse\nfalse\nnone\nnone\none\ntwo\n\nthree\nnone' "$RIME_SAN"
run_integration "string_dynamic"     tests/integration/string_dynamic.rime      $'0\ntrue\ntrue\n40\nfalse\ntrue\n44\n0\ntrue\ntrue\nhello, rime!\n12\nabc\nfoobar\nababababab\n10\n0\nstable\noptional' "$RIME_SAN"
run_integration "match_cleanup"      tests/integration/match_cleanup.rime      $'chosen\ntrue\ntrue\nother' "$RIME_SAN"
run_integration "string_methods"    tests/integration/string_methods.rime       $'hello world\ntrue\ntrue\ntrue\n8\n9\n42' "$RIME_SAN"
run_integration "str_slice"          tests/integration/str_slice.rime          $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "str_find"           tests/integration/str_find.rime           $'true\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "str_methods"        tests/integration/str_methods.rime        $'true\ntrue\ntrue\ntrue\nfalse\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "str_prefix"         tests/integration/str_prefix.rime         $'true\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse' "$RIME_SAN"
run_integration "str_trim_parse"     tests/integration/str_trim_parse.rime     $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "http_parse"         tests/integration/http_parse.rime         $'true\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "json_parse"         tests/integration/json_parse.rime         $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\nfalse\nfalse\nfalse\nfalse' "$RIME_SAN"
run_integration "json_unescape"      tests/integration/json_unescape.rime      $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "json_array"        tests/integration/json_array.rime         $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue' "$RIME_SAN"
run_integration "json_build"        tests/integration/json_build.rime         $'0\n42\n-42\n1000000\ntrue\ntrue\ntrue\n4\ntrue\n-7\ntrue\ntrue\nx\ntrue\ntrue\ntrue\ntrue\n0' "$RIME_SAN"
run_integration "http_server"       tests/integration/http_server.rime        $'true\ntrue\ntrue\ntrue\nGET\n/hello?name=rime\n/hello\nname=rime\nHTTP/1.1\nyes\nnone\nlocalhost\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nhello, rime\ntrue\ntrue\ntrue\ntrue\ntrue\nping\ntrue\ntrue\ntrue\ntrue\nfalse' "$RIME_SAN"
run_integration "http_keepalive"    tests/integration/http_keepalive.rime    $'true\ntrue\ntrue\nGET\n/one\ntrue\ntrue\ntrue\none\ntrue\ntrue\n/two\ntrue\ntrue\ntwo\ntrue\nfalse\ntrue\n1\nhelper\ntrue\nfalse' "$RIME_SAN"
run_integration "http_pipeline"     tests/integration/http_pipeline.rime     $'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n3\ntrue\n/one\n/two\n/three\ntrue\ntrue\ntrue\n2\nok\nok\ntrue\nfalse' "$RIME_SAN"
RIME_OS_TEST_ENV=from-env run_integration "stdlib_os" tests/integration/stdlib_os.rime $'true\n0\n0\n0\nfrom-env\nfrom-env\ntrue\nfallback2\nfalse\ntrue\ntrue\ntrue\nalpha\nbeta\ntrue\nfalse\ntrue\nalpha\nbeta\ntrue\nfalse\nfalse' "$RIME_SAN"
run_integration "stdlib_breadth" tests/integration/stdlib_breadth.rime $'true\nfalse\ntrue\n1970\n1\n1\n0\n0\n0\n2023\n11\n14\n22\n13\n20\n2000\n2\n29\n951782400\n1700000000\n-1\ntrue\nfrom-rime\nfrom-rime\ntrue\ntrue\nfalse\ntrue\nhello\ntrue\ntrue\ntrue\n6\n-1\n3\n-1\nbcd\n42\n77\ntrue\nfalse\nfile.txt\n/a/b\ntxt\nfile\n/a/b/c.txt\n/a/b/c.txt\ntrue\ntrue\ninline-7\ntrue\nfalse\ntrue\ntrue\ntrue\n-1\n-1\n0\n6\nbeta\n11\n11\ngamma\n17\n18\n17\n-1\ntrue\nalpha\nbeta\ngamma\nfallback\n0\ntrue\ntrue\ntrue\nfalse\n0\ntrue' "$RIME_SAN"
run_integration "vec_dynamic"        tests/integration/vec_dynamic.rime         $'0\n2\ntrue\n10\ntrue\nfalse\n2\n0\nnone\ntrue\n100\nfalse\n81\n9\n9\nfalse\n100\n2\n1\n0\ntrue\nnone\n0\ntrue' "$RIME_SAN"
run_integration "slice_lifetime"     tests/integration/slice_lifetime.rime      $'3\n20\n4\n20\n40\n10\n0' "$RIME_SAN"
run_integration "vec_stdlib"         tests/integration/vec_stdlib.rime          $'2\ntrue\n2\n8' "$RIME_SAN"
run_integration "vec_core"           tests/integration/vec_core.rime            $'0\n2\ntrue\n3\ntrue\n5\n7\n2\n0\ntrue' "$RIME_SAN"
run_integration "vec_index"          tests/integration/vec_index.rime           $'10\n30\nworld\n60' "$RIME_SAN"
run_integration "for_loop"           tests/integration/for_loop.rime            $'60\n10\n3600\n10\n0\n3\n9\n8\n3\n0\n63\n6\n14\n13\n3\n4\n22' "$RIME_SAN"
run_integration "map_basic"          tests/integration/map_basic.rime           $'0\ntrue\n2\ntrue\nfalse\n11\n-1\ntrue\nfalse\n1\n0\ntrue\n2\n3\ntrue\nfalse' "$RIME_SAN"
run_integration "container_drop"     tests/integration/container_drop.rime      $'2\n1\n2\n3\n4\n0\n5\n6\ntrue\n99\nfalse\n8\n7\n10\n11\ntrue\n13\n0\n14' "$RIME_SAN"
run_integration "map_stdlib"         tests/integration/map_stdlib.rime          $'1\n2\n-1' "$RIME_SAN"
run_integration "map_keys"           tests/integration/map_keys.rime            $'3\n6\n60\n3\n2\n0\n9\n2' "$RIME_SAN"
run_integration "tcp_self"           tests/integration/tcp_self.rime            $'true\ntrue\ntrue\ntrue\n4\nping\npong\nfalse' "$RIME_SAN"
run_integration "udp_self"           tests/integration/udp_self.rime            $'true\ntrue\ntrue\n4\nping\ntrue\n4\npong\ntrue\n5\npong2\n0\n0\nfalse' "$RIME_SAN"

echo "=== Negative & diagnostic tests (build/rime-san ASan+UBSan) ==="
run_negative "immutable_assign"        tests/negative/immutable_assign.rime        "E0244" "$RIME_SAN"
run_negative "missing_inout"           tests/negative/missing_inout.rime           "E0234" "$RIME_SAN"
run_negative "immutable_inout"         tests/negative/immutable_inout.rime         "E0235" "$RIME_SAN"
run_negative "type_mismatch"           tests/negative/type_mismatch.rime           "E0220" "$RIME_SAN"
run_negative "undefined_var"           tests/negative/undefined_var.rime           "E0240" "$RIME_SAN"
run_negative "break_outside_loop"      tests/negative/break_outside_loop.rime      "E0224" "$RIME_SAN"
run_negative "lifetime_tick"           tests/negative/lifetime_tick.rime           "E0003" "$RIME_SAN"
run_negative "bad_struct_field"        tests/negative/bad_struct_field.rime        "E0254" "$RIME_SAN"
run_negative "print_aggregate"         tests/negative/print_aggregate.rime         "E0604" "$RIME_SAN"
run_negative "non_exhaustive_match"    tests/negative/non_exhaustive_match.rime    "E0320" "$RIME_SAN"
run_negative "non_exhaustive_option"   tests/negative/non_exhaustive_option.rime   "E0320" "$RIME_SAN"
run_negative "trait_bound_fail"        tests/negative/trait_bound_fail.rime        "E0312" "$RIME_SAN"
run_negative "missing_trait_method"    tests/negative/missing_trait_method.rime    "E0316" "$RIME_SAN"
run_negative "try_wrong_return"        tests/negative/try_wrong_return.rime        "E0305" "$RIME_SAN"
run_negative "comptime_infinite_loop"  tests/negative/comptime_infinite_loop.rime  "E0330" "$RIME_SAN"
run_negative "match_arm_type_mismatch" tests/negative/match_arm_type_mismatch.rime "E0326" "$RIME_SAN"

# Phase 8 modules & C ABI negative tests (build/rime-san ASan+UBSan)
run_negative "missing_module"        tests/negative/missing_module.rime        "E0601" "$RIME_SAN"
run_negative "unknown_import_name"   tests/negative/unknown_import_name.rime   "E0603" "$RIME_SAN"
run_negative "import_private"        tests/negative/import_private.rime        "E0603" "$RIME_SAN"
run_negative "import_private_pkg"    tests/negative/import_private_pkg.rime    "E0603" "$RIME_SAN"
run_negative "pub_pkg_bad_name"      tests/negative/pub_pkg_bad_name.rime      "E0122" "$RIME_SAN"
run_negative "circular_import"       tests/negative/circular_import.rime       "E0602" "$RIME_SAN"
run_negative "ambiguous_module_fn"   tests/negative/ambiguous_module_fn.rime "E0605" "$RIME_SAN"
run_negative "extern_bad_abi"        tests/negative/extern_bad_abi.rime        "E0143" "$RIME_SAN"
run_negative "extern_with_body"      tests/negative/extern_with_body.rime      "E0144" "$RIME_SAN"
run_negative "extern_generic"        tests/negative/extern_generic.rime        "E0207" "$RIME_SAN"
run_negative "args_bad_method"       tests/negative/args_bad_method.rime       "E0506" "$RIME_SAN"
run_negative "main_bad_param"        tests/negative/main_bad_param.rime        "E0238" "$RIME_SAN"
run_negative "file_bad_method"      tests/negative/file_bad_method.rime       "E0506" "$RIME_SAN"
run_negative "file_open_bad_args"   tests/negative/file_open_bad_args.rime    "E0231" "$RIME_SAN"
run_negative "string_bad_method"   tests/negative/string_bad_method.rime    "E0506" "$RIME_SAN"
run_negative "string_from_bad_args" tests/negative/string_from_bad_args.rime "E0231" "$RIME_SAN"
run_negative "udp_bad_method"      tests/negative/udp_bad_method.rime       "E0506" "$RIME_SAN"
run_negative "udp_bad_args"        tests/negative/udp_bad_args.rime         "E0231" "$RIME_SAN"

echo "=== Adversarial memory-safety tests (build/rime-san ASan+UBSan) ==="
run_negative "use_after_move"          tests/adversarial_memory/use_after_move.rime          "E0401" "$RIME_SAN"
run_negative "double_move"             tests/adversarial_memory/double_move.rime             "E0402" "$RIME_SAN"
run_negative "move_in_loop"            tests/adversarial_memory/move_in_loop.rime            "E0403" "$RIME_SAN"
run_negative "partial_move_conflict"   tests/adversarial_memory/partial_move_conflict.rime   "E0404" "$RIME_SAN"
run_negative "move_borrowed_param"     tests/adversarial_memory/move_borrowed_param.rime     "E0405" "$RIME_SAN"
run_negative "alias_outlives_source"    tests/adversarial_memory/alias_outlives_source.rime    "E0406" "$RIME_SAN"
run_negative "alias_used_after_scope"   tests/adversarial_memory/alias_used_after_source_scope.rime "E0406" "$RIME_SAN"
run_negative "slice_push_while_live"    tests/adversarial_memory/slice_push_while_live.rime    "E0440" "$RIME_SAN"
run_negative "slice_pop_while_live"     tests/adversarial_memory/slice_pop_while_live.rime     "E0440" "$RIME_SAN"
run_negative "slice_set_while_live"     tests/adversarial_memory/slice_set_while_live.rime     "E0440" "$RIME_SAN"
run_negative "slice_clear_while_live"   tests/adversarial_memory/slice_clear_while_live.rime   "E0440" "$RIME_SAN"
run_negative "slice_pass_vec_while_live" tests/adversarial_memory/slice_pass_vec_while_live.rime "E0440" "$RIME_SAN"
run_negative "slice_return"            tests/adversarial_memory/slice_return.rime            "E0441" "$RIME_SAN"
run_negative "slice_outlives_vec"      tests/adversarial_memory/slice_outlives_vec.rime      "E0442" "$RIME_SAN"
run_negative "slice_call_conflict"     tests/adversarial_memory/slice_call_conflict.rime     "E0443" "$RIME_SAN"
run_negative "slice_store_struct"      tests/adversarial_memory/slice_store_struct.rime      "E0444" "$RIME_SAN"
run_negative "slice_store_vec"         tests/adversarial_memory/slice_store_vec.rime         "E0444" "$RIME_SAN"
run_negative "slice_store_map"         tests/adversarial_memory/slice_store_map.rime         "E0444" "$RIME_SAN"
run_negative "slice_temp_vec"          tests/adversarial_memory/slice_temp_vec.rime          "E0445" "$RIME_SAN"
run_negative "slice_alias_mutate"     tests/adversarial_memory/slice_alias_mutate.rime     "E0440" "$RIME_SAN"
run_negative "slice_alias_mutate_from_alias" tests/adversarial_memory/slice_alias_mutate_from_alias.rime "E0440" "$RIME_SAN"
run_negative "slice_wrap_option"      tests/adversarial_memory/slice_wrap_option.rime      "E0444" "$RIME_SAN"
run_negative "slice_spawn"            tests/adversarial_memory/slice_spawn.rime            "E0444" "$RIME_SAN"
run_negative "slice_channel"          tests/adversarial_memory/slice_channel.rime          "E0444" "$RIME_SAN"
run_negative "aliasing_inout_inout"    tests/adversarial_memory/aliasing_inout_inout.rime    "E0410" "$RIME_SAN"
run_negative "aliasing_inout_read"     tests/adversarial_memory/aliasing_inout_read.rime     "E0411" "$RIME_SAN"
run_negative "region_escape_return"    tests/adversarial_memory/region_escape_return.rime    "E0420" "$RIME_SAN"
run_negative "region_escape_assign"    tests/adversarial_memory/region_escape_assign.rime    "E0421" "$RIME_SAN"
run_negative "unsafe_fn_outside_block" tests/adversarial_memory/unsafe_fn_outside_block.rime "E0430" "$RIME_SAN"
run_negative "noalloc_violation"       tests/adversarial_memory/noalloc_violation.rime       "E0431" "$RIME_SAN"
run_negative "noio_violation"          tests/adversarial_memory/noio_violation.rime          "E0432" "$RIME_SAN"
run_negative "pure_violation"          tests/adversarial_memory/pure_violation.rime          "E0433" "$RIME_SAN"

echo "=== Adversarial concurrency tests (build/rime-san ASan+UBSan) ==="
run_negative "spawn_inout_alias"       tests/adversarial_concurrency/spawn_inout_alias.rime       "E0501" "$RIME_SAN"
run_negative "spawn_inout_read_race"   tests/adversarial_concurrency/spawn_inout_read_race.rime   "E0501" "$RIME_SAN"
run_negative "task_escape_return"      tests/adversarial_concurrency/task_escape_return.rime      "E0502" "$RIME_SAN"
run_negative "task_escape_tail"        tests/adversarial_concurrency/task_escape_tail.rime        "E0502" "$RIME_SAN"
run_negative "spawn_inner_region_ref"  tests/adversarial_concurrency/spawn_inner_region_ref.rime  "E0503" "$RIME_SAN"
run_negative "pure_async_violation"    tests/adversarial_concurrency/pure_async_violation.rime    "E0433" "$RIME_SAN"
run_negative "await_outside_async"     tests/negative/await_outside_async.rime                     "E0509" "$RIME_SAN"
run_negative "await_non_async"         tests/negative/await_non_async.rime                         "E0510" "$RIME_SAN"
run_negative "unawaited_async"         tests/negative/unawaited_async.rime                         "E0502" "$RIME_SAN"
run_negative "async_in_pure"           tests/negative/async_in_pure.rime                           "E0433" "$RIME_SAN"
run_negative "spawn_bad_expr"          tests/adversarial_concurrency/spawn_bad_expr.rime          "E0505" "$RIME_SAN"

echo "=== CLI mode smoke checks (--tokens / --ast / --mir / --stats / --release / --legacy-c99) ==="
"$RIME" --tokens  tests/integration/hello.rime >/dev/null && pass "cli --tokens" || fail "cli --tokens"
"$RIME" --ast     tests/integration/adts_match.rime >/dev/null && pass "cli --ast" || fail "cli --ast"
"$RIME" --mir-raw tests/integration/mir_opt.rime >/dev/null && pass "cli --mir-raw" || fail "cli --mir-raw"
MIR_STATS="$("$RIME" --mir tests/integration/mir_opt.rime --release --stats 2>&1 >/dev/null)"
[[ "$MIR_STATS" == *"folds="* && "$MIR_STATS" == *"dead="* ]] && pass "cli --mir --release --stats" || fail "cli --mir --release --stats got [$MIR_STATS]"
OUT_DEV="$("$RIME" run tests/integration/regions_drop.rime --dev)"
[[ "$OUT_DEV" == $'21\n1\n2\n3\n2\n3\n200\n100\n7' ]] && pass "cli --dev (MIR)" || fail "cli --dev got [$OUT_DEV]"
OUT_REL="$("$RIME" run tests/integration/mir_opt.rime --release)"
[[ "$OUT_REL" == $'42\n2\n1' ]] && pass "cli --release (MIR opt)" || fail "cli --release got [$OUT_REL]"
OUT_LEG="$("$RIME" run tests/integration/regions_drop.rime --legacy-c99)"
[[ "$OUT_LEG" == $'21\n1\n2\n3\n2\n3\n200\n100\n7' ]] && pass "cli --legacy-c99 parity" || fail "cli --legacy-c99 got [$OUT_LEG]"

echo "=== Phase 7 tooling checks (init / cache / test / fmt / lint / doc / lsp) ==="
TMP_P7="$(mktemp -d /tmp/rime_p7_XXXXXX)"
trap 'rm -rf "$TMP_P7" "$CACHE_TMP"' EXIT

if "${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -I. compiler/mir/analysis.cpp tests/mir_analysis_test.cpp -o "$TMP_P7/mir_analysis_test" >/dev/null 2>&1 \
   && "$TMP_P7/mir_analysis_test" >/dev/null; then
    pass "MIR analysis unit tests"
else
    fail "MIR analysis unit tests"
fi

VERSION_OUT="$("$RIME" --version 2>&1)"
VERSION_ALIAS_OUT="$("$RIME" version 2>&1)"
if [[ "$VERSION_OUT" == *"rime 0.1.0-stable"* ]] \
   && [[ "$VERSION_OUT" == *"default-debug-backend:"* ]] \
   && [[ "$VERSION_OUT" == "$VERSION_ALIAS_OUT" ]]; then
    pass "cli --version"
else
    fail "cli --version got [$VERSION_OUT] / [$VERSION_ALIAS_OUT]"
fi
DOCTOR_OUT="$("$RIME" doctor 2>&1)" && DOCTOR_RC=0 || DOCTOR_RC=$?
if [ "$DOCTOR_RC" -eq 0 ] \
   && [[ "$DOCTOR_OUT" == *"c compiler:"*"(ok)"* ]] \
   && [[ "$DOCTOR_OUT" == *"cache limit:"* ]] \
   && [[ "$DOCTOR_OUT" == *"registry:"* ]]; then
    pass "cli doctor"
else
    fail "cli doctor (rc=$DOCTOR_RC) got [$DOCTOR_OUT]"
fi
AARCH64_ASM="$TMP_P7/hello_aarch64.s"
if "$RIME" --emit-asm tests/integration/hello.rime --arch aarch64 > "$AARCH64_ASM" 2>/dev/null \
   && grep -q 'stp x29, x30' "$AARCH64_ASM" \
   && grep -q 'bl fwrite' "$AARCH64_ASM" \
   && grep -q '\.file 1 "tests/integration/hello.rime"' "$AARCH64_ASM" \
   && grep -qE '^[[:space:]]*\.loc 1 2 ' "$AARCH64_ASM"; then
    pass "cli --emit-asm --arch aarch64"
else
    fail "cli --emit-asm --arch aarch64"
fi
set +e
AARCH64_UNKNOWN_OUT="$("$RIME" --emit-asm tests/integration/hello.rime --arch riscv64 2>&1)"
AARCH64_UNKNOWN_RC=$?
AARCH64_NEEDS_NATIVE_OUT="$("$RIME" check tests/integration/hello.rime --arch aarch64 2>&1)"
AARCH64_NEEDS_NATIVE_RC=$?
set -e
if [ "$AARCH64_UNKNOWN_RC" -ne 0 ] \
   && [[ "$AARCH64_UNKNOWN_OUT" == *"unknown --arch 'riscv64'"* ]] \
   && [ "$AARCH64_NEEDS_NATIVE_RC" -ne 0 ] \
   && [[ "$AARCH64_NEEDS_NATIVE_OUT" == *"--arch requires --native or --emit-asm"* ]]; then
    pass "cli --arch validation diagnostics"
else
    fail "cli --arch validation diagnostics got rc=$AARCH64_UNKNOWN_RC [$AARCH64_UNKNOWN_OUT] / rc=$AARCH64_NEEDS_NATIVE_RC [$AARCH64_NEEDS_NATIVE_OUT]"
fi
if "$RIME" --emit-asm tests/integration/str_methods.rime --arch aarch64 \
       >"$TMP_P7/a64_str_cmp.s" 2>"$TMP_P7/a64_str_cmp.err" \
   && grep -q 'bl .Lrime_str_cmp' "$TMP_P7/a64_str_cmp.s"; then
    pass "cli --emit-asm --arch aarch64 supports string ordering"
else
    fail "cli --emit-asm --arch aarch64 supports string ordering: $(cat "$TMP_P7/a64_str_cmp.err")"
fi
MACOS_X86_ASM="$TMP_P7/const_chain_macos_x86.s"
MACOS_ARM_ASM="$TMP_P7/const_chain_macos_arm64.s"
WINDOWS_X86_ASM="$TMP_P7/hello_windows_x86.s"
if "$RIME" --emit-asm tests/integration/const_chain.rime --arch x86_64 --os macos > "$MACOS_X86_ASM" 2>/dev/null \
   && "$RIME" --emit-asm tests/integration/const_chain.rime --arch aarch64 --os macos > "$MACOS_ARM_ASM" 2>/dev/null \
   && grep -q '^_main:' "$MACOS_X86_ASM" \
   && grep -q 'call _printf' "$MACOS_X86_ASM" \
   && ! grep -q '@PLT' "$MACOS_X86_ASM" \
   && ! grep -q 'GNU-stack' "$MACOS_X86_ASM" \
   && grep -q '^_main:' "$MACOS_ARM_ASM" \
   && grep -q '@PAGE' "$MACOS_ARM_ASM" \
   && grep -q 'bl _printf' "$MACOS_ARM_ASM" \
   && grep -q 'sub sp, sp, #16' "$MACOS_ARM_ASM" \
   && ! grep -q 'GNU-stack' "$MACOS_ARM_ASM" \
   && "$RIME" --emit-asm tests/integration/hello.rime --arch x86_64 --os windows > "$WINDOWS_X86_ASM" 2>/dev/null \
   && grep -q '^main:' "$WINDOWS_X86_ASM" \
   && grep -q 'call .Lrime_win_fwrite' "$WINDOWS_X86_ASM" \
   && grep -q 'call __getreent' "$WINDOWS_X86_ASM" \
   && ! grep -q '@PLT' "$WINDOWS_X86_ASM" \
   && ! grep -q 'GNU-stack' "$WINDOWS_X86_ASM"; then
    pass "cli --emit-asm --os macos and windows"
else
    fail "cli --emit-asm --os macos and windows"
fi
set +e
MACOS_UNKNOWN_OUT="$("$RIME" --emit-asm tests/integration/hello.rime --os plan9 2>&1)"
MACOS_UNKNOWN_RC=$?
set -e
WIN_ARM_ASM="$TMP_P7/win_a64.s"
"$RIME" --emit-asm tests/integration/hello.rime --native --os windows --arch aarch64 > "$WIN_ARM_ASM" 2>&1
WIN_ARM_RC=$?
if [ "$MACOS_UNKNOWN_RC" -ne 0 ] \
   && [[ "$MACOS_UNKNOWN_OUT" == *"unknown --os 'plan9'"* ]] \
   && [ "$WIN_ARM_RC" -eq 0 ] \
   && grep -q '^main:' "$WIN_ARM_ASM" \
   && grep -q 'bl \.Lrime_win_stdout' "$WIN_ARM_ASM" \
   && ! grep -q ':got:\|:got_lo12:\|GNU-stack' "$WIN_ARM_ASM"; then
    pass "cli --os validation diagnostics and Windows AArch64 asm"
else
    fail "cli --os validation diagnostics got rc=$MACOS_UNKNOWN_RC [$MACOS_UNKNOWN_OUT] / win_arm rc=$WIN_ARM_RC"
fi
DEBUG_INFO_BIN="$TMP_P7/debug_info_bin"
if "$RIME" build tests/integration/hello.rime --release --debug-info --no-native -o "$DEBUG_INFO_BIN" >/dev/null 2>&1 \
   && [[ "$("$DEBUG_INFO_BIN")" == "hello from rime" ]] \
   && readelf -S "$DEBUG_INFO_BIN" 2>/dev/null | grep -q '\.debug_info'; then
    pass "cli --release --debug-info emits DWARF"
else
    fail "cli --release --debug-info emits DWARF"
fi
if make install DESTDIR="$TMP_P7/install" PREFIX=/usr >/dev/null 2>&1 \
   && [[ -x "$TMP_P7/install/usr/bin/rime" ]] \
   && [[ "$("$TMP_P7/install/usr/bin/rime" --version)" == *"rime 0.1.0-stable"* ]]; then
    pass "make install"
else
    fail "make install"
fi

"$RIME" init "$TMP_P7/app" >/dev/null \
    && [[ -f "$TMP_P7/app/rime.toml" && -f "$TMP_P7/app/src/main.rime" && -f "$TMP_P7/app/tests/basic_test.rime" ]] \
    && pass "tooling init" || fail "tooling init"

"$RIME" build "$TMP_P7/app" --stats >/dev/null 2>&1 \
    && CACHE_OUT="$("$RIME" build "$TMP_P7/app" --stats 2>&1)" \
    && [[ "$CACHE_OUT" == *"cache: hit"* ]] \
    && pass "tooling build cache hit" || fail "tooling build cache hit got [$CACHE_OUT]"

# Function-granular object cache (RIME_FN_CACHE=1 forces it with gcc; tcc enables it by default).
"$RIME" init "$TMP_P7/fnapp" >/dev/null \
    && RIME_FN_CACHE=1 "$RIME" build "$TMP_P7/fnapp" --stats --no-native >/dev/null 2>&1 \
    && perl -pi -e 's/hello from fnapp/hello from fn cache/' "$TMP_P7/fnapp/src/main.rime" \
    && FN_OUT="$(RIME_FN_CACHE=1 "$RIME" build "$TMP_P7/fnapp" --stats --no-native 2>&1)" \
    && [[ "$FN_OUT" == *"cache: functions"*"hit"* ]] \
    && [[ "$("$RIME" run "$TMP_P7/fnapp")" == "hello from fn cache" ]] \
    && pass "tooling function-granular cache" || fail "tooling function-granular cache got [$FN_OUT]"

RUN_APP="$("$RIME" run "$TMP_P7/app" 2>&1)"
[[ "$RUN_APP" == "hello from app" ]] \
    && pass "tooling manifest run" || fail "tooling manifest run got [$RUN_APP]"

# Local path dependencies in a manifest, including a transitive dependency.
cp -R tests/manifest "$TMP_P7/manifest"
MANIFEST_OUT="$("$RIME" run "$TMP_P7/manifest/app" --release 2>&1)"
[[ "$MANIFEST_OUT" == $'hello from helper\n42\n7' ]] \
    && pass "manifest local path dependency (transitive)" || fail "manifest local path dependency got [$MANIFEST_OUT]"
MANIFEST_NATIVE_OUT="$("$RIME" run "$TMP_P7/manifest/app" 2>&1)"
[[ "$MANIFEST_NATIVE_OUT" == "$MANIFEST_OUT" ]] \
    && pass "manifest local path dependency native parity" || fail "manifest local path dependency native got [$MANIFEST_NATIVE_OUT]"
"$RIME" build "$TMP_P7/manifest/app" --release >/dev/null 2>&1
MANIFEST_CACHE_OUT="$("$RIME" build "$TMP_P7/manifest/app" --release --stats 2>&1)"
[[ "$MANIFEST_CACHE_OUT" == *"cache: hit"* ]] \
    && pass "manifest local path dependency cache key" || fail "manifest local path dependency cache got [$MANIFEST_CACHE_OUT]"
MANIFEST_SAN_OUT="$("$RIME_SAN" run "$TMP_P7/manifest/app" --release 2>&1)"
[[ "$MANIFEST_SAN_OUT" == $'hello from helper\n42\n7' ]] \
    && pass "manifest local path dependency sanitizer" || fail "manifest local path dependency sanitizer got [$MANIFEST_SAN_OUT]"
perl -pi -e 's/hello from helper/hello from helper v2/' "$TMP_P7/manifest/dep/src/main.rime"
MANIFEST_CHANGED_OUT="$("$RIME" run "$TMP_P7/manifest/app" --release 2>&1)"
[[ "$MANIFEST_CHANGED_OUT" == $'hello from helper v2\n42\n7' ]] \
    && pass "manifest local path dependency cache invalidation" || fail "manifest local path dependency cache invalidation got [$MANIFEST_CHANGED_OUT]"
set +e
MISSING_DEP_OUT="$("$RIME" check "$TMP_P7/manifest/missing" 2>&1)"
MISSING_DEP_RC=$?
CYCLE_DEP_OUT="$("$RIME" check "$TMP_P7/manifest/cycle_a" 2>&1)"
CYCLE_DEP_RC=$?
set -e
[[ "$MISSING_DEP_RC" -ne 0 && "$MISSING_DEP_OUT" == *"dependency 'ghost' path '../does_not_exist' is not a directory"* ]] \
    && pass "manifest missing dependency path diagnostic" || fail "manifest missing dependency path got rc=$MISSING_DEP_RC [$MISSING_DEP_OUT]"
[[ "$CYCLE_DEP_RC" -ne 0 && "$CYCLE_DEP_OUT" == *"dependency cycle detected"* ]] \
    && pass "manifest dependency cycle diagnostic" || fail "manifest dependency cycle got rc=$CYCLE_DEP_RC [$CYCLE_DEP_OUT]"

# Lockfile records resolved path dependencies, including transitive ones.
MANIFEST_LOCK="$TMP_P7/manifest/app/rime.lock"
if [[ -f "$MANIFEST_LOCK" ]] \
   && grep -q '^\[package\.helper\]$' "$MANIFEST_LOCK" \
   && grep -q '^\[package\.leaf\]$' "$MANIFEST_LOCK" \
   && grep -q '^version = "0\.2\.0"$' "$MANIFEST_LOCK"; then
    pass "manifest lockfile records resolved dependencies"
else
    fail "manifest lockfile records resolved dependencies: $(cat "$MANIFEST_LOCK" 2>/dev/null)"
fi

# Version constraints on path dependencies.
cp -R tests/manifest "$TMP_P7/manifest_versions"
perl -pi -e 's/helper = \{ path = "\.\.\/dep" \}/helper = { path = "..\/dep", version = "^0.2.0" }/' "$TMP_P7/manifest_versions/app/rime.toml"
VERSION_OK_OUT="$("$RIME" run "$TMP_P7/manifest_versions/app" --release 2>&1)"
[[ "$VERSION_OK_OUT" == $'hello from helper\n42\n7' ]] \
    && pass "manifest path dependency version constraint" || fail "manifest path dependency version constraint got [$VERSION_OK_OUT]"
perl -pi -e 's/\^0\.2\.0/^1.0.0/' "$TMP_P7/manifest_versions/app/rime.toml"
set +e
VERSION_FAIL_OUT="$("$RIME" run "$TMP_P7/manifest_versions/app" --release 2>&1)"
VERSION_FAIL_RC=$?
set -e
[[ "$VERSION_FAIL_RC" -ne 0 && "$VERSION_FAIL_OUT" == *"dependency 'helper' version '0.2.0' does not satisfy '^1.0.0'"* ]] \
    && pass "manifest version constraint mismatch diagnostic" || fail "manifest version constraint mismatch got rc=$VERSION_FAIL_RC [$VERSION_FAIL_OUT]"

# Local registry resolution, highest matching version, lockfile pinning, checksums.
cp -R tests/registry "$TMP_P7/registry"
REGISTRY_ROOT="$TMP_P7/registry"
REG_CACHE="$TMP_P7/registry_cache"
REG_OUT="$(RIME_REGISTRY="$REGISTRY_ROOT" RIME_CACHE_DIR="$REG_CACHE" "$RIME" run "$TMP_P7/registry/app" --release 2>&1)"
[[ "$REG_OUT" == "greet 1.3.0" ]] \
    && pass "registry resolves highest matching version" || fail "registry resolves highest matching version got [$REG_OUT]"
REG_LOCK="$TMP_P7/registry/app/rime.lock"
if [[ -f "$REG_LOCK" ]] && grep -q '^version = "1\.3\.0"$' "$REG_LOCK" && grep -q '^checksum = "fnv1a64:' "$REG_LOCK"; then
    pass "registry lockfile records version and checksum"
else
    fail "registry lockfile records version and checksum: $(cat "$REG_LOCK" 2>/dev/null)"
fi
cp -R "$REGISTRY_ROOT/greet/1.3.0" "$REGISTRY_ROOT/greet/1.4.0"
perl -pi -e 's/1\.3\.0/1.4.0/g' "$REGISTRY_ROOT/greet/1.4.0/rime.toml" "$REGISTRY_ROOT/greet/1.4.0/src/main.rime"
rm -rf "$TMP_P7/registry/app/target" "$REG_CACHE"
REG_PIN_OUT="$(RIME_REGISTRY="$REGISTRY_ROOT" RIME_CACHE_DIR="$REG_CACHE" "$RIME" run "$TMP_P7/registry/app" --release 2>&1)"
[[ "$REG_PIN_OUT" == "greet 1.3.0" ]] \
    && pass "registry lockfile pins resolved version" || fail "registry lockfile pins resolved version got [$REG_PIN_OUT]"
perl -pi -e 's/greet 1\.3\.0/greet tampered/' "$REGISTRY_ROOT/greet/1.3.0/src/main.rime"
rm -rf "$TMP_P7/registry/app/target" "$REG_CACHE"
set +e
REG_BAD_OUT="$(RIME_REGISTRY="$REGISTRY_ROOT" RIME_CACHE_DIR="$REG_CACHE" "$RIME" run "$TMP_P7/registry/app" --release 2>&1)"
REG_BAD_RC=$?
set -e
[[ "$REG_BAD_RC" -ne 0 && "$REG_BAD_OUT" == *"checksum mismatch for dependency 'greet' version '1.3.0'"* ]] \
    && pass "registry checksum mismatch diagnostic" || fail "registry checksum mismatch got rc=$REG_BAD_RC [$REG_BAD_OUT]"
perl -pi -e 's/greet tampered/greet 1.3.0/' "$REGISTRY_ROOT/greet/1.3.0/src/main.rime"
rm -f "$REG_LOCK"
rm -rf "$TMP_P7/registry/app/target" "$REG_CACHE"
REG_UNLOCKED_OUT="$(RIME_REGISTRY="$REGISTRY_ROOT" RIME_CACHE_DIR="$REG_CACHE" "$RIME" run "$TMP_P7/registry/app" --release 2>&1)"
[[ "$REG_UNLOCKED_OUT" == "greet 1.4.0" ]] \
    && pass "registry re-resolves without lockfile" || fail "registry re-resolves without lockfile got [$REG_UNLOCKED_OUT]"
cp -R tests/registry/app "$TMP_P7/registry/app_nomatch"
perl -pi -e 's/\^1\.2\.0/^9.0.0/' "$TMP_P7/registry/app_nomatch/rime.toml"
rm -rf "$TMP_P7/registry/app_nomatch/target"
set +e
REG_NOMATCH_OUT="$(RIME_REGISTRY="$REGISTRY_ROOT" RIME_CACHE_DIR="$REG_CACHE" "$RIME" check "$TMP_P7/registry/app_nomatch" 2>&1)"
REG_NOMATCH_RC=$?
set -e
[[ "$REG_NOMATCH_RC" -ne 0 && "$REG_NOMATCH_OUT" == *"satisfies '^9.0.0'"* ]] \
    && pass "registry no matching version diagnostic" || fail "registry no matching version got rc=$REG_NOMATCH_RC [$REG_NOMATCH_OUT]"

# Static HTTP registry: index plus per-version tarballs, cached and pinned offline.
HTTP_REG_PID=""
cleanup_http_registry() {
    if [[ -n "$HTTP_REG_PID" ]]; then
        kill "$HTTP_REG_PID" 2>/dev/null || true
        wait "$HTTP_REG_PID" 2>/dev/null || true
        HTTP_REG_PID=""
    fi
}
trap 'cleanup_http_registry; rm -rf "$TMP_P7" "$CACHE_TMP"' EXIT
mkdir -p "$TMP_P7/http_registry/greet"
cp -R tests/registry/greet/. "$TMP_P7/http_registry/greet/"
for v in 1.2.0 1.3.0 2.0.0; do
    tar -czf "$TMP_P7/http_registry/greet/$v.tar.gz" -C "$TMP_P7/http_registry/greet/$v" .
done
printf '1.2.0\n1.3.0\n2.0.0\n' > "$TMP_P7/http_registry/greet/index"
cp -R tests/registry/app "$TMP_P7/http_app"
cat > "$TMP_P7/registry_server.py" <<'PY'
import http.server, os, sys
os.chdir(sys.argv[1])
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), http.server.SimpleHTTPRequestHandler)
with open(sys.argv[2], "w") as f:
    f.write(str(srv.server_address[1]))
srv.serve_forever()
PY
python3 "$TMP_P7/registry_server.py" "$TMP_P7/http_registry" "$TMP_P7/http_port" >/dev/null 2>&1 &
HTTP_REG_PID=$!
for _ in $(seq 1 50); do
    [[ -s "$TMP_P7/http_port" ]] && break
    sleep 0.1
done
HTTP_REG_PORT="$(cat "$TMP_P7/http_port")"
HTTP_REG_URL="http://127.0.0.1:$HTTP_REG_PORT"
HTTP_REG_CACHE="$TMP_P7/http_registry_cache"
HTTP_REG_OUT="$(RIME_REGISTRY="$HTTP_REG_URL" RIME_REGISTRY_CACHE="$HTTP_REG_CACHE" "$RIME" run "$TMP_P7/http_app" --release 2>&1)"
[[ "$HTTP_REG_OUT" == "greet 1.3.0" ]] \
    && pass "HTTP registry resolves highest matching version" || fail "HTTP registry resolves highest matching version got [$HTTP_REG_OUT]"
if [[ -f "$HTTP_REG_CACHE/greet/1.3.0/rime.toml" ]] \
   && grep -q '^version = "1\.3\.0"$' "$TMP_P7/http_app/rime.lock" \
   && grep -q '^checksum = "fnv1a64:' "$TMP_P7/http_app/rime.lock"; then
    pass "HTTP registry caches package and records lockfile"
else
    fail "HTTP registry caches package and records lockfile"
fi
cleanup_http_registry
rm -rf "$TMP_P7/http_app/target"
HTTP_REG_OFFLINE_OUT="$(RIME_REGISTRY="$HTTP_REG_URL" RIME_REGISTRY_CACHE="$HTTP_REG_CACHE" "$RIME" run "$TMP_P7/http_app" --release 2>&1)"
[[ "$HTTP_REG_OFFLINE_OUT" == "greet 1.3.0" ]] \
    && pass "HTTP registry lockfile works offline from cache" || fail "HTTP registry offline lockfile got [$HTTP_REG_OFFLINE_OUT]"

# Cross-package constraint unification across diamond dependencies.
cp -R tests/registry_unify "$TMP_P7/registry_unify"
UNIFY_REGISTRY="$TMP_P7/registry_unify/registry"
UNIFY_CACHE="$TMP_P7/registry_unify_cache"
UNIFY_OUT="$(RIME_REGISTRY="$UNIFY_REGISTRY" RIME_CACHE_DIR="$UNIFY_CACHE" "$RIME" run "$TMP_P7/registry_unify/app" --release 2>&1)"
if [[ "$UNIFY_OUT" == "12" ]] \
   && grep -q '^version = "1\.2\.0"$' "$TMP_P7/registry_unify/app/rime.lock"; then
    pass "registry unifies diamond version constraints"
else
    fail "registry unifies diamond version constraints got [$UNIFY_OUT]"
fi
cp -R "$TMP_P7/registry_unify/app" "$TMP_P7/registry_unify/app_order"
rm -rf "$TMP_P7/registry_unify/app_order/rime.lock" "$TMP_P7/registry_unify/app_order/target"
cat > "$TMP_P7/registry_unify/app_order/rime.toml" <<'EOF'
[package]
name = "app_order"
version = "0.1.0"
entry = "src/main.rime"

[dependencies]
libc = { version = "^1.0.0" }
a = { version = "*" }
EOF
UNIFY_ORDER_OUT="$(RIME_REGISTRY="$UNIFY_REGISTRY" RIME_CACHE_DIR="$UNIFY_CACHE" "$RIME" run "$TMP_P7/registry_unify/app_order" --release 2>&1)"
[[ "$UNIFY_ORDER_OUT" == "12" ]] \
    && pass "registry unifies constraints regardless of declaration order" || fail "registry constraint order got [$UNIFY_ORDER_OUT]"
cp -R "$TMP_P7/registry_unify/app" "$TMP_P7/registry_unify/app_conflict"
rm -rf "$TMP_P7/registry_unify/app_conflict/rime.lock" "$TMP_P7/registry_unify/app_conflict/target"
cat > "$TMP_P7/registry_unify/app_conflict/rime.toml" <<'EOF'
[package]
name = "app_conflict"
version = "0.1.0"
entry = "src/main.rime"

[dependencies]
libc = { version = "=1.5.0" }
a = { version = "*" }
EOF
set +e
UNIFY_CONFLICT_OUT="$(RIME_REGISTRY="$UNIFY_REGISTRY" RIME_CACHE_DIR="$UNIFY_CACHE" "$RIME" check "$TMP_P7/registry_unify/app_conflict" 2>&1)"
UNIFY_CONFLICT_RC=$?
set -e
if [[ "$UNIFY_CONFLICT_RC" -ne 0 && "$UNIFY_CONFLICT_OUT" == *"no version of dependency 'libc'"* \
   && "$UNIFY_CONFLICT_OUT" == *"=1.5.0"* && "$UNIFY_CONFLICT_OUT" == *"=1.2.0"* ]]; then
    pass "registry reports unsatisfiable unified constraint"
else
    fail "registry conflict got rc=$UNIFY_CONFLICT_RC [$UNIFY_CONFLICT_OUT]"
fi

# Publishing to a local registry directory, refusing duplicates, and consuming it.
cp -R tests/registry/app "$TMP_P7/pub_app"
rm -rf "$TMP_P7/pub_local" "$TMP_P7/pub_local_cache"
PUB_LOCAL_OUT="$("$RIME" publish tests/registry/greet/1.3.0 --registry "$TMP_P7/pub_local" 2>&1)"
if [[ "$PUB_LOCAL_OUT" == "published greet 1.3.0 to $TMP_P7/pub_local" ]] \
   && [ -f "$TMP_P7/pub_local/greet/1.3.0/rime.toml" ] \
   && [ -f "$TMP_P7/pub_local/greet/1.3.0/src/main.rime" ]; then
    pass "publish to local registry"
else
    fail "publish to local registry got [$PUB_LOCAL_OUT]"
fi
set +e
PUB_DUP_OUT="$("$RIME" publish tests/registry/greet/1.3.0 --registry "$TMP_P7/pub_local" 2>&1)"
PUB_DUP_RC=$?
set -e
[[ "$PUB_DUP_RC" -ne 0 && "$PUB_DUP_OUT" == *"already exists"* ]] \
    && pass "publish rejects duplicate version" || fail "publish duplicate got rc=$PUB_DUP_RC [$PUB_DUP_OUT]"
PUB_LOCAL_RUN="$(RIME_REGISTRY="$TMP_P7/pub_local" RIME_REGISTRY_CACHE="$TMP_P7/pub_local_cache" "$RIME" run "$TMP_P7/pub_app" --release 2>&1)"
[[ "$PUB_LOCAL_RUN" == "greet 1.3.0" ]] \
    && pass "published local package resolves" || fail "published local package got [$PUB_LOCAL_RUN]"

# Publishing through the reference authenticated HTTP registry server.
rm -rf "$TMP_P7/pub_http_root" "$TMP_P7/pub_http_cache" "$TMP_P7/pub_http.log"
mkdir -p "$TMP_P7/pub_http_root"
python3 tools/registry_server.py "$TMP_P7/pub_http_root" --port 0 --token publish-secret >"$TMP_P7/pub_http.log" 2>/dev/null &
HTTP_REG_PID=$!
PUB_HTTP_PORT=""
for _ in $(seq 1 50); do
    PUB_HTTP_PORT="$(sed -n 's/^listening on .*:\([0-9][0-9]*\)$/\1/p' "$TMP_P7/pub_http.log" | head -1)"
    [[ -n "$PUB_HTTP_PORT" ]] && break
    sleep 0.1
done
PUB_HTTP_URL="http://127.0.0.1:$PUB_HTTP_PORT"
set +e
PUB_HTTP_OUT="$(RIME_REGISTRY_TOKEN=publish-secret "$RIME" publish tests/registry/greet/1.3.0 --registry "$PUB_HTTP_URL" 2>&1)"
PUB_HTTP_RC=$?
set -e
[[ "$PUB_HTTP_RC" -eq 0 && "$PUB_HTTP_OUT" == *"published greet 1.3.0"* ]] \
    && pass "publish to authenticated HTTP registry" || fail "publish to HTTP registry got rc=$PUB_HTTP_RC [$PUB_HTTP_OUT]"
set +e
PUB_BAD_OUT="$(RIME_REGISTRY_TOKEN=wrong "$RIME" publish tests/registry/greet/1.3.0 --registry "$PUB_HTTP_URL" 2>&1)"
PUB_BAD_RC=$?
set -e
[[ "$PUB_BAD_RC" -ne 0 ]] \
    && pass "publish rejects invalid HTTP token" || fail "publish invalid token got rc=$PUB_BAD_RC [$PUB_BAD_OUT]"
PUB_HTTP_RUN="$(RIME_REGISTRY="$PUB_HTTP_URL" RIME_REGISTRY_CACHE="$TMP_P7/pub_http_cache" "$RIME" run "$TMP_P7/pub_app" --release 2>&1)"
[[ "$PUB_HTTP_RUN" == "greet 1.3.0" ]] \
    && pass "published HTTP package resolves" || fail "published HTTP package got [$PUB_HTTP_RUN]"
cleanup_http_registry

# Shared cross-project binary cache: same content in two project dirs compiles
# once; a cache hit works even when the C compiler wrapper fails afterwards.
mkdir -p "$TMP_P7/proj1" "$TMP_P7/proj2" "$TMP_P7/shared_cache"
printf 'pub fn main() -> i32 {\n    println(7)\n    return 0\n}\n' > "$TMP_P7/proj1/main.rime"
cp "$TMP_P7/proj1/main.rime" "$TMP_P7/proj2/main.rime"
cat > "$TMP_P7/cc_wrapper.sh" <<'CC_EOF'
#!/bin/sh
if [ -f "$CC_FAIL_FLAG" ]; then exit 1; fi
exec gcc "$@"
CC_EOF
chmod +x "$TMP_P7/cc_wrapper.sh"
RIME_CACHE_DIR="$TMP_P7/shared_cache" CC_FAIL_FLAG="$TMP_P7/cc_fail" \
    "$RIME" build "$TMP_P7/proj1/main.rime" --cc "$TMP_P7/cc_wrapper.sh" -o "$TMP_P7/proj1/out" >/dev/null 2>&1
touch "$TMP_P7/cc_fail"
if RIME_CACHE_DIR="$TMP_P7/shared_cache" CC_FAIL_FLAG="$TMP_P7/cc_fail" \
        "$RIME" build "$TMP_P7/proj2/main.rime" --cc "$TMP_P7/cc_wrapper.sh" -o "$TMP_P7/proj2/out" >/dev/null 2>&1 \
   && [ "$("$TMP_P7/proj2/out")" = "7" ] \
   && [ "$(find "$TMP_P7/shared_cache/bin" -type f | wc -l)" -eq 1 ]; then
    pass "tooling shared cache across projects"
else
    fail "tooling shared cache across projects"
fi

# Shared cache hard size limit with automatic LRU cleanup: two ~17 KB
# binaries under a 0.03 MB limit leave only the newest entry.
mkdir -p "$TMP_P7/limited1" "$TMP_P7/limited2" "$TMP_P7/limited_cache"
printf 'pub fn main() -> i32 {\n    println(11)\n    return 0\n}\n' > "$TMP_P7/limited1/main.rime"
printf 'pub fn main() -> i32 {\n    println(12)\n    return 0\n}\n' > "$TMP_P7/limited2/main.rime"
RIME_CACHE_DIR="$TMP_P7/limited_cache" RIME_CACHE_LIMIT_MB=0.03 \
    "$RIME" build "$TMP_P7/limited1/main.rime" -o "$TMP_P7/limited1/out" >/dev/null 2>&1
sleep 0.05
RIME_CACHE_DIR="$TMP_P7/limited_cache" RIME_CACHE_LIMIT_MB=0.03 \
    "$RIME" build "$TMP_P7/limited2/main.rime" -o "$TMP_P7/limited2/out" >/dev/null 2>&1
LIMITED_COUNT="$(find "$TMP_P7/limited_cache/bin" -type f | wc -l)"
LIMITED_SIZE="$(du -sb "$TMP_P7/limited_cache/bin" | cut -f1)"
if [ "$LIMITED_COUNT" -eq 1 ] && [ "$LIMITED_SIZE" -le 31457 ]; then
    pass "tooling shared cache size limit and cleanup"
else
    fail "tooling shared cache size limit and cleanup (count=$LIMITED_COUNT size=$LIMITED_SIZE)"
fi

# Lean-build budget: a 100k-line program builds with peak RSS under 500 MB
# and a shared cache under 200 MB.
if python3 - "$RIME" "$TMP_P7/lean100k.rime" "$TMP_P7/lean_cache" "$TMP_P7/lean_bin" <<'PY'
import os, resource, subprocess, sys
rime, src, cache, out = sys.argv[1:5]
with open(src, "w") as f:
    f.write("pub fn main() -> i32 {\n")
    for i in range(25000):
        f.write(f"    let v{i} = {i}\n")
    f.write("    println(v0)\n    return 0\n}\n")
env = dict(os.environ, RIME_CACHE_DIR=cache)
env.pop("RIME_CACHE_LIMIT_MB", None)
p = subprocess.run([rime, "build", src, "--native", "-o", out], env=env, capture_output=True, text=True)
if p.returncode != 0:
    print("build failed:", p.stderr)
    sys.exit(1)
rss_mb = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1024.0
total = 0
for dp, _, fns in os.walk(cache):
    for fn in fns:
        total += os.path.getsize(os.path.join(dp, fn))
run = subprocess.run([out], capture_output=True, text=True)
print(f"rss={rss_mb:.1f}MB cache={total}B out={run.stdout.strip()!r}")
sys.exit(0 if rss_mb < 500 and total < 200 * 1024 * 1024 and run.stdout.strip() == "0" else 2)
PY
then
    pass "lean-build budget (100k lines under 500 MB RAM and 200 MB cache)"
else
    fail "lean-build budget (100k lines under 500 MB RAM and 200 MB cache)"
fi

TEST_APP="$("$RIME_SAN" test "$TMP_P7/app/tests" 2>&1)"
[[ "$TEST_APP" == *"PASS: test_basic_math"* ]] \
    && pass "tooling test runner" || fail "tooling test runner got [$TEST_APP]"

cat >"$TMP_P7/ugly.rime" <<'EOF'
@pure
fn  Add( a : i32 , b : i32 ) -> i32 {
let x= -1 + a - b ;
return x;
}
fn  main()->i32{
let v : Option< i32 > = Option.Some(Add( 10 , 20 ));
return 0;
}
EOF
set +e
"$RIME" fmt --check "$TMP_P7/ugly.rime" >/dev/null 2>&1
FMT_RC1=$?
set -e
"$RIME" fmt --write "$TMP_P7/ugly.rime" \
    && FMT_OUT1="$(cat "$TMP_P7/ugly.rime")" \
    && "$RIME" fmt --check "$TMP_P7/ugly.rime" >/dev/null 2>&1 \
    && "$RIME" fmt --write "$TMP_P7/ugly.rime" \
    && FMT_OUT2="$(cat "$TMP_P7/ugly.rime")" \
    && [[ "$FMT_RC1" -ne 0 && "$FMT_OUT1" == "$FMT_OUT2" && "$FMT_OUT1" == *"Option<i32>"* ]] \
    && pass "tooling fmt (--check / --write / idempotent)" || fail "tooling fmt"

cat >"$TMP_P7/compact.rime" <<'EOF'
pub struct Pair{x:i64,y:i64}
fn  main()->i32{let x:i32=1;return x;}
EOF
FMT_COMPACT="$("$RIME" fmt "$TMP_P7/compact.rime")"
printf '%s\n' "$FMT_COMPACT" > "$TMP_P7/compact_fmt.rime"
if [[ "$FMT_COMPACT" == *$'pub struct Pair {\n    x: i64,\n    y: i64\n}'* \
   && "$FMT_COMPACT" == *$'fn main() -> i32 {\n    let x: i32 = 1;\n    return x;\n}'* ]] \
   && "$RIME" fmt --check "$TMP_P7/compact_fmt.rime" >/dev/null 2>&1; then
    pass "tooling fmt AST-guided block and declaration layout"
else
    fail "tooling fmt AST-guided got [$FMT_COMPACT]"
fi

cat >"$TMP_P7/long.rime" <<'EOF'
fn main() -> i32 { let value: i64 = very_long_function_name(100000, 200000, 300000, 400000, 500000, 600000, 700000, 800000, 900000, 1000000, 1100000, 1200000); return 0; }
EOF
FMT_LONG="$("$RIME" fmt "$TMP_P7/long.rime")"
printf '%s\n' "$FMT_LONG" > "$TMP_P7/long_fmt.rime"
FMT_LONG_MAX="$(printf '%s\n' "$FMT_LONG" | awk '{ if (length($0) > m) m = length($0) } END { print m }')"
if [[ "$FMT_LONG" == *$',\n'* && "$FMT_LONG_MAX" -le 100 ]] \
   && "$RIME" fmt --check "$TMP_P7/long_fmt.rime" >/dev/null 2>&1; then
    pass "tooling fmt wraps long lines at token boundaries"
else
    fail "tooling fmt long lines (max=$FMT_LONG_MAX) got [$FMT_LONG]"
fi

cat >"$TMP_P7/lint.rime" <<'EOF'
struct bad_struct { x: i32 }
fn BadName(BadParam: i32) -> i32 {
    let unused_val: i32 = 1;
    var never_mut: i32 = 2;
    unsafe {}
    return never_mut + BadParam;
    let dead: i32 = 9;
}
fn main() -> i32 {
    return BadName(1);
}
EOF
LINT_OUT="$("$RIME_SAN" lint "$TMP_P7/lint.rime" 2>&1)"
if [[ "$LINT_OUT" == *"W0601"* && "$LINT_OUT" == *"W0602"* && "$LINT_OUT" == *"W0603"* && "$LINT_OUT" == *"W0604"* && "$LINT_OUT" == *"W0605"* ]]; then
    pass "tooling lint (W0601-W0605)"
else
    fail "tooling lint missing codes: $LINT_OUT"
fi

LINT_INT="$("$RIME" lint tests/integration 2>&1)"
[[ "$LINT_INT" == *"0 warning(s)"* ]] \
    && pass "tooling lint clean on integration suite" || fail "tooling lint integration got [$LINT_INT]"

cat >"$TMP_P7/lib.rime" <<'EOF'
/// A 2D point.
pub struct Point {
    x: i32,
    y: i32,
}
/// Computes sum of coordinates.
@pure
pub fn sum_pt(p: Point) -> i32 {
    return p.x + p.y;
}
/// Internal helper.
fn secret() -> i32 {
    return 0;
}
EOF
"$RIME_SAN" doc "$TMP_P7/lib.rime" -o "$TMP_P7/API.md" >/dev/null
DOC_MD="$(cat "$TMP_P7/API.md")"
if [[ "$DOC_MD" == *"struct Point"* && "$DOC_MD" == *"fn sum_pt"* && "$DOC_MD" == *"pure"* && "$DOC_MD" != *"secret"* ]]; then
    pass "tooling doc"
else
    fail "tooling doc got [$DOC_MD]"
fi

cat >"$TMP_P7/docmod.rime" <<'EOF'
/// Imported helper.
pub fn imported_helper() -> i32 {
    return 7;
}
EOF
cat >"$TMP_P7/docuse.rime" <<'EOF'
use docmod
/// Uses the import.
pub fn use_helper() -> i32 {
    return imported_helper();
}
EOF
"$RIME_SAN" doc "$TMP_P7/docuse.rime" -o "$TMP_P7/API2.md" >/dev/null
DOC2_MD="$(cat "$TMP_P7/API2.md")"
if [[ "$DOC2_MD" == *"imported_helper"* \
   && "$DOC2_MD" == *"Imported helper."* \
   && "$DOC2_MD" == *"use_helper"* \
   && "$DOC2_MD" == *"Effects: \`pure\`"* ]]; then
    pass "tooling doc resolves use imports and documents module APIs"
else
    fail "tooling doc imports got [$DOC2_MD]"
fi

if python3 - "$RIME_SAN" <<'PY'
import json, subprocess, sys
rime = sys.argv[1]
def frame(obj):
    b = json.dumps(obj).encode("utf-8")
    return f"Content-Length: {len(b)}\r\n\r\n".encode("ascii") + b
good = "fn greet(x: i32) -> i32 {\n    return x + 1;\n}\nfn main() -> i32 {\n    return greet(41);\n}\n"
bad = "fn broken() -> i32 { return missing_var; }\n"
dot = "fn main() -> i32 {\n    let s = \"hi\".len()\n    return 0\n}\n"
inp = b"".join([
    frame({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}),
    frame({"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": "file:///a.rime", "languageId": "rime", "version": 1, "text": good}}}),
    frame({"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": "file:///bad.rime", "languageId": "rime", "version": 1, "text": bad}}}),
    frame({"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": "file:///dot.rime", "languageId": "rime", "version": 1, "text": dot}}}),
    frame({"jsonrpc": "2.0", "id": 2, "method": "textDocument/documentSymbol", "params": {"textDocument": {"uri": "file:///a.rime"}}}),
    frame({"jsonrpc": "2.0", "id": 3, "method": "textDocument/hover", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}}}),
    frame({"jsonrpc": "2.0", "id": 4, "method": "textDocument/definition", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}}}),
    frame({"jsonrpc": "2.0", "id": 5, "method": "textDocument/completion", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}}}),
    frame({"jsonrpc": "2.0", "id": 6, "method": "textDocument/references", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}, "context": {"includeDeclaration": True}}}),
    frame({"jsonrpc": "2.0", "id": 7, "method": "textDocument/references", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}, "context": {"includeDeclaration": False}}}),
    frame({"jsonrpc": "2.0", "id": 8, "method": "textDocument/prepareRename", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}}}),
    frame({"jsonrpc": "2.0", "id": 9, "method": "textDocument/rename", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}, "newName": "welcome"}}),
    frame({"jsonrpc": "2.0", "id": 10, "method": "textDocument/rename", "params": {"textDocument": {"uri": "file:///a.rime"}, "position": {"line": 4, "character": 12}, "newName": "1bad"}}),
    frame({"jsonrpc": "2.0", "id": 11, "method": "textDocument/completion", "params": {"textDocument": {"uri": "file:///dot.rime"}, "position": {"line": 1, "character": 17}}}),
    frame({"jsonrpc": "2.0", "id": 12, "method": "shutdown", "params": None}),
    frame({"jsonrpc": "2.0", "method": "exit", "params": None}),
])
p = subprocess.run([rime, "lsp"], input=inp, capture_output=True)
assert p.returncode == 0
raw, i, msgs = p.stdout, 0, []
while i < len(raw):
    end = raw.index(b"\r\n\r\n", i)
    ln = int([l.split(":", 1)[1].strip() for l in raw[i:end].decode().split("\r\n") if l.lower().startswith("content-length")][0])
    msgs.append(json.loads(raw[end+4:end+4+ln]))
    i = end + 4 + ln
assert any(m.get("id") == 1 and "capabilities" in m.get("result", {}) for m in msgs)
init = next(m for m in msgs if m.get("id") == 1)["result"]["capabilities"]
assert "completionProvider" in init and init.get("referencesProvider") and "renameProvider" in init
assert any(m.get("method") == "textDocument/publishDiagnostics" and m["params"]["uri"] == "file:///bad.rime" and m["params"]["diagnostics"] for m in msgs)
assert any(m.get("id") == 2 and len(m.get("result", [])) == 2 for m in msgs)
assert any(m.get("id") == 3 and m.get("result") is not None for m in msgs)
assert any(m.get("id") == 4 and m.get("result") is not None for m in msgs)
c5 = next(m for m in msgs if m.get("id") == 5)["result"]
assert {"greet", "main", "return", "fn", "i32"} <= {i["label"] for i in c5}
refs6 = next(m for m in msgs if m.get("id") == 6)["result"]
assert len(refs6) == 2 and all(loc["uri"] == "file:///a.rime" for loc in refs6)
refs7 = next(m for m in msgs if m.get("id") == 7)["result"]
assert len(refs7) == 1
assert next(m for m in msgs if m.get("id") == 8)["result"].get("placeholder") == "greet"
ren9 = next(m for m in msgs if m.get("id") == 9)["result"]
edits9 = ren9["changes"]["file:///a.rime"]
assert len(edits9) == 2 and all(e["newText"] == "welcome" for e in edits9)
err10 = next(m for m in msgs if m.get("id") == 10)
assert err10.get("error", {}).get("code") == -32602
c11 = next(m for m in msgs if m.get("id") == 11)["result"]
assert {"len", "push", "as_str"} <= {i["label"] for i in c11}
PY
then
    pass "tooling lsp (stdio JSON-RPC 2.0)"
else
    fail "tooling lsp (stdio JSON-RPC 2.0)"
fi

if python3 - "$RIME" "$TMP_P7" <<'PY'
import json, os, subprocess, sys
rime, tmp = sys.argv[1], sys.argv[2]
root = os.path.join(tmp, "lsp_cross")
os.makedirs(root, exist_ok=True)
app = os.path.join(root, "app.rime")
helper = os.path.join(root, "helper.rime")
with open(helper, "w") as f:
    f.write('pub fn greet() -> str {\n    return "hi"\n}\n')
with open(app, "w") as f:
    f.write('use helper\n\npub fn main() -> i32 {\n    println(greet())\n    return 0\n}\n')
app_uri = "file://" + app
helper_uri = "file://" + helper
def frame(obj):
    b = json.dumps(obj).encode("utf-8")
    return f"Content-Length: {len(b)}\r\n\r\n".encode("ascii") + b
msgs_in = [
    {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}},
    {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": app_uri, "languageId": "rime", "version": 1, "text": open(app).read()}}},
    {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_uri, "languageId": "rime", "version": 1, "text": open(helper).read()}}},
    {"jsonrpc": "2.0", "id": 2, "method": "textDocument/definition", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 3, "character": 12}}},
    {"jsonrpc": "2.0", "id": 3, "method": "textDocument/completion", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 3, "character": 12}}},
    {"jsonrpc": "2.0", "id": 4, "method": "textDocument/references", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 3, "character": 12}, "context": {"includeDeclaration": True}}},
    {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 3, "character": 12}, "newName": "salute"}},
    {"jsonrpc": "2.0", "id": 6, "method": "textDocument/rename", "params": {"textDocument": {"uri": helper_uri}, "position": {"line": 0, "character": 7}, "newName": "salute"}},
    {"jsonrpc": "2.0", "id": 7, "method": "textDocument/hover", "params": {"textDocument": {"uri": app_uri}, "position": {"line": 3, "character": 12}}},
    {"jsonrpc": "2.0", "id": 8, "method": "shutdown", "params": None},
    {"jsonrpc": "2.0", "method": "exit", "params": None},
]
p = subprocess.run([rime, "lsp"], input=b"".join(frame(m) for m in msgs_in), capture_output=True)
assert p.returncode == 0, p.stderr.decode("utf-8", "replace")
raw, i, msgs = p.stdout, 0, []
while i < len(raw):
    end = raw.index(b"\r\n\r\n", i)
    hdr = raw[i:end].decode("ascii")
    ln = int([l.split(":", 1)[1].strip() for l in hdr.split("\r\n") if l.lower().startswith("content-length")][0])
    msgs.append(json.loads(raw[end+4:end+4+ln]))
    i = end + 4 + ln
diags = [m for m in msgs if m.get("method") == "textDocument/publishDiagnostics"]
assert any(d["params"]["uri"] == app_uri and d["params"]["diagnostics"] == [] for d in diags)
defn = next(m for m in msgs if m.get("id") == 2)["result"]
assert defn["uri"] == helper_uri and defn["range"]["start"]["line"] == 0
comp = next(m for m in msgs if m.get("id") == 3)["result"]
assert any(x.get("label") == "greet" for x in comp)
refs = next(m for m in msgs if m.get("id") == 4)["result"]
assert {r["uri"] for r in refs} == {app_uri, helper_uri}
ren5 = next(m for m in msgs if m.get("id") == 5)["result"]["changes"]
assert set(ren5.keys()) == {app_uri, helper_uri}
assert len(ren5[app_uri]) == 1 and len(ren5[helper_uri]) == 1
ren6 = next(m for m in msgs if m.get("id") == 6)["result"]["changes"]
assert set(ren6.keys()) == {app_uri, helper_uri}
hover = next(m for m in msgs if m.get("id") == 7)["result"]
assert "greet" in hover["contents"]["value"]
PY
then
    pass "tooling lsp cross-file imports (diagnostics/definition/completion/references/rename/hover)"
else
    fail "tooling lsp cross-file imports (diagnostics/definition/completion/references/rename/hover)"
fi

if python3 - "$RIME" "$TMP_P7" <<'PY'
import json, os, subprocess, sys
rime, tmp = sys.argv[1], sys.argv[2]
root = os.path.join(tmp, "lsp_index")
os.makedirs(root, exist_ok=True)
helper = os.path.join(root, "helper.rime")
app = os.path.join(root, "app.rime")
shadow = os.path.join(root, "shadow.rime")
helper_text = 'pub fn square(x: i64) -> i64 {\n    return x * x\n}\n'
app_text = 'use helper\n\npub fn main() -> i32 {\n    println(square(4))\n    return 0\n}\n'
shadow_text = 'pub fn main() -> i32 {\n    let x: i64 = 1\n    if true {\n        let x: i64 = 2\n        println(x)\n    }\n    println(x)\n    return 0\n}\n'
with open(helper, "w") as f: f.write(helper_text)
with open(app, "w") as f: f.write(app_text)
with open(shadow, "w") as f: f.write(shadow_text)
helper_uri = "file://" + helper
app_uri = "file://" + app
shadow_uri = "file://" + shadow
def frame(obj):
    b = json.dumps(obj).encode("utf-8")
    return f"Content-Length: {len(b)}\r\n\r\n".encode("ascii") + b
msgs_in = [
    {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}},
    {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": helper_uri, "languageId": "rime", "version": 1, "text": helper_text}}},
    {"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": shadow_uri, "languageId": "rime", "version": 1, "text": shadow_text}}},
    {"jsonrpc": "2.0", "id": 2, "method": "textDocument/references", "params": {"textDocument": {"uri": helper_uri}, "position": {"line": 0, "character": 8}, "context": {"includeDeclaration": True}}},
    {"jsonrpc": "2.0", "id": 3, "method": "textDocument/references", "params": {"textDocument": {"uri": shadow_uri}, "position": {"line": 1, "character": 8}, "context": {"includeDeclaration": True}}},
    {"jsonrpc": "2.0", "id": 4, "method": "textDocument/references", "params": {"textDocument": {"uri": shadow_uri}, "position": {"line": 1, "character": 8}, "context": {"includeDeclaration": False}}},
    {"jsonrpc": "2.0", "id": 5, "method": "textDocument/rename", "params": {"textDocument": {"uri": shadow_uri}, "position": {"line": 1, "character": 8}, "newName": "y"}},
    {"jsonrpc": "2.0", "id": 6, "method": "textDocument/semanticTokens/full", "params": {"textDocument": {"uri": shadow_uri}}},
    {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None},
    {"jsonrpc": "2.0", "method": "exit", "params": None},
]
p = subprocess.run([rime, "lsp"], input=b"".join(frame(m) for m in msgs_in), capture_output=True)
assert p.returncode == 0, p.stderr.decode("utf-8", "replace")
raw, i, msgs = p.stdout, 0, []
while i < len(raw):
    end = raw.index(b"\r\n\r\n", i)
    hdr = raw[i:end].decode("ascii")
    ln = int([l.split(":", 1)[1].strip() for l in hdr.split("\r\n") if l.lower().startswith("content-length")][0])
    msgs.append(json.loads(raw[end+4:end+4+ln]))
    i = end + 4 + ln
caps = next(m for m in msgs if m.get("id") == 1)["result"]["capabilities"]
assert "semanticTokensProvider" in caps and caps["semanticTokensProvider"]["full"] is True
assert "keyword" in caps["semanticTokensProvider"]["legend"]["tokenTypes"]
refs_helper = next(m for m in msgs if m.get("id") == 2)["result"]
assert {r["uri"] for r in refs_helper} == {helper_uri, app_uri}, refs_helper
refs_outer = next(m for m in msgs if m.get("id") == 3)["result"]
assert [r["range"]["start"]["line"] for r in refs_outer] == [1, 6], refs_outer
refs_outer_no_decl = next(m for m in msgs if m.get("id") == 4)["result"]
assert [r["range"]["start"]["line"] for r in refs_outer_no_decl] == [6], refs_outer_no_decl
ren = next(m for m in msgs if m.get("id") == 5)["result"]["changes"]
assert set(ren.keys()) == {shadow_uri}
assert [e["range"]["start"]["line"] for e in ren[shadow_uri]] == [1, 6], ren
sem = next(m for m in msgs if m.get("id") == 6)["result"]["data"]
assert len(sem) > 0 and len(sem) % 5 == 0
kinds = {sem[i] for i in range(3, len(sem), 5)}
assert {0, 1, 2, 8}.issubset(kinds), kinds
PY
then
    pass "tooling lsp semantic tokens and scope-aware references/rename across project files"
else
    fail "tooling lsp semantic tokens and scope-aware references/rename across project files"
fi

echo "=== Examples (build/rime) ==="
run_integration "example cli_parser"       examples/cli_parser.rime       $'build linux\nbuild other\ntest parser\nerror: missing target\nerror: unknown --target\nerror: unknown command\nhelp\n4' "$RIME"
run_integration "example arena_ast"        examples/arena_ast.rime        $'10\n7\n9\ntrue' "$RIME"
run_integration "example graph_bfs"        examples/graph_bfs.rime        $'1\n2\n-1\n8' "$RIME"
run_integration "example worker_pool"      examples/worker_pool.rime      $'62\n1000\n2' "$RIME"
run_integration "example custom_allocator" examples/custom_allocator.rime $'0\n8\n-1\n0\n42' "$RIME"
run_integration "example http_handler"     examples/http_handler.rime     $'200\nok\n200\nrime\n404\nnot found\n405\nmethod not allowed\nhandled by libc puts\ntrue' "$RIME"

# Phase 8 legacy backend parity for modules / extern C
OUT_MOD_LEG="$("$RIME" run tests/integration/modules_stdlib.rime --legacy-c99 2>&1)"
[[ "$OUT_MOD_LEG" == $'10\n3\n9\n8\ntrue\nfalse\n10\n15\n1024' ]] && pass "cli --legacy-c99 modules_stdlib parity" || fail "cli --legacy-c99 modules_stdlib got [$OUT_MOD_LEG]"
OUT_EXT_LEG="$("$RIME" run tests/integration/extern_c.rime --legacy-c99 2>&1)"
[[ "$OUT_EXT_LEG" == $'7\n4\n5' ]] && pass "cli --legacy-c99 extern_c parity" || fail "cli --legacy-c99 extern_c got [$OUT_EXT_LEG]"

echo "=== Phase 8 interop checks (C header, static/shared libraries) ==="
TMP_P8="$(mktemp -d /tmp/rime_p8_XXXXXX)"
trap 'rm -rf "$TMP_P7" "$TMP_P8"' EXIT

cat >"$TMP_P8/rime_math.rime" <<'EOF'
pub fn add(a: i32, b: i32) -> i32 {
    return a + b
}
EOF
"$RIME" --emit-h "$TMP_P8/rime_math.rime" -o "$TMP_P8/rime_math.h" \
    && grep -q 'rm_fn_add' "$TMP_P8/rime_math.h" \
    && grep -q 'rime_str' "$TMP_P8/rime_math.h" \
    && pass "phase8 --emit-h header" || fail "phase8 --emit-h header"

cat >"$TMP_P8/consumer.c" <<'EOF'
#include <stdio.h>
#include "rime_math.h"
int main(void) { printf("%d\n", rm_fn_add(40, 2)); return 0; }
EOF

"$RIME" build "$TMP_P8/rime_math.rime" --lib -o "$TMP_P8/librime_math.a" \
    && gcc "$TMP_P8/consumer.c" "$TMP_P8/librime_math.a" -o "$TMP_P8/consumer_a" \
    && [[ "$("$TMP_P8/consumer_a")" == "42" ]] \
    && pass "phase8 static library (--lib)" || fail "phase8 static library (--lib)"

"$RIME" build "$TMP_P8/rime_math.rime" --shared -o "$TMP_P8/librime_math.so" \
    && gcc "$TMP_P8/consumer.c" -L"$TMP_P8" -lrime_math -o "$TMP_P8/consumer_so" \
    && [[ "$(LD_LIBRARY_PATH="$TMP_P8" "$TMP_P8/consumer_so")" == "42" ]] \
    && pass "phase8 shared library (--shared)" || fail "phase8 shared library (--shared)"

"$RIME" build "$TMP_P8/rime_math.rime" --lib --legacy-c99 -o "$TMP_P8/liblegacy.a" \
    && gcc "$TMP_P8/consumer.c" "$TMP_P8/liblegacy.a" -o "$TMP_P8/consumer_legacy" \
    && [[ "$("$TMP_P8/consumer_legacy")" == "42" ]] \
    && pass "phase8 static library (--lib --legacy-c99)" || fail "phase8 static library (--lib --legacy-c99)"

"$RIME" --emit-c "$TMP_P8/rime_math.rime" --lib | grep -q 'extern int32_t rm_fn_add' \
    && pass "phase8 --emit-c --lib exports pub functions" || fail "phase8 --emit-c --lib exports pub functions"

echo "=== Robustness regression checks (adversarial nesting) ==="
python3 - "$TMP_P7/deep_nesting.rime" <<'PY'
import sys
with open(sys.argv[1], "w") as f:
    f.write("pub fn main() -> i32 {\n")
    f.write("if true {\n" * 20000)
    f.write("println(1)\n")
    f.write("}\n" * 20000)
    f.write("    return 0\n}\n")
PY
run_negative "deep_nesting" "$TMP_P7/deep_nesting.rime" "E0150" "$RIME_SAN"
printf 'fn t({\n=\n' > "$TMP_P7/parse_progress.rime"
set +e
out="$(timeout 5 "$RIME_SAN" check "$TMP_P7/parse_progress.rime" 2>&1)"
rc=$?
set -e
if [[ "$rc" -ne 0 && "$rc" -ne 124 && "$rc" -ne 137 && "$out" == *"E0105"* ]]; then
    pass "parser error recovery makes progress"
else
    fail "parser error recovery makes progress (rc=$rc)"
fi

echo "=== Native x86-64 backend checks ==="
NATIVE_RT="$TMP_P7/native_runtime.c"
"$RIME" --emit-native-runtime > "$NATIVE_RT"
if "$RIME" --emit-asm tests/integration/hello.rime > "$TMP_P7/hello.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/hello.s" "$NATIVE_RT" -pthread -o "$TMP_P7/hello_native" 2>/dev/null \
   && [ "$("$TMP_P7/hello_native")" = "hello from rime" ] \
   && grep -q '\.file 1 "tests/integration/hello.rime"' "$TMP_P7/hello.s" \
   && grep -qE '^[[:space:]]*\.loc 1 2 ' "$TMP_P7/hello.s" \
   && readelf --debug-dump=decodedline "$TMP_P7/hello_native" 2>/dev/null | grep -q 'hello.rime'; then
    pass "native hello (--emit-asm) with DWARF line table"
else
    fail "native hello (--emit-asm) with DWARF line table"
fi
cat > "$TMP_P7/native_dbg.rime" <<'EOF'
fn add(a: i64, b: i64) -> i64 {
    let total: i64 = a + b
    return total
}
pub fn main() -> i32 {
    let x: i64 = add(20, 22)
    println(x)
    return 0
}
EOF
if "$RIME" build "$TMP_P7/native_dbg.rime" --native --release --debug-info -o "$TMP_P7/native_dbg" >/dev/null 2>&1 \
   && [ "$("$TMP_P7/native_dbg")" = "42" ] \
   && readelf --debug-dump=info "$TMP_P7/native_dbg" 2>/dev/null > "$TMP_P7/native_dbg.info" \
   && grep -q 'DW_TAG_subprogram' "$TMP_P7/native_dbg.info" \
   && grep -q 'DW_TAG_variable' "$TMP_P7/native_dbg.info" \
   && grep -q 'DW_TAG_base_type' "$TMP_P7/native_dbg.info" \
   && grep -qE 'DW_AT_name[[:space:]]*: add$' "$TMP_P7/native_dbg.info" \
   && grep -qE 'DW_AT_name[[:space:]]*: total$' "$TMP_P7/native_dbg.info"; then
    pass "native --debug-info emits variables and types"
else
    fail "native --debug-info emits variables and types"
fi
RIME_ABS="$(cd "$(dirname "$RIME")" && pwd)/$(basename "$RIME")"
if (cd "$TMP_P7" && RIME_CACHE_DIR="$TMP_P7/prof_cache" "$RIME_ABS" build "$TMP_P7/native_dbg.rime" --native --release --profile -o "$TMP_P7/prof_bin" >/dev/null 2>&1 \
    && "$TMP_P7/prof_bin" >/dev/null \
    && [ -f "$TMP_P7/gmon.out" ]); then
    pass "native --profile produces gmon.out"
else
    fail "native --profile produces gmon.out"
fi
cat > "$TMP_P7/fake_debugger.sh" <<'EOF'
#!/bin/sh
echo "FAKE_ARGS:$*"
if [ "$1" = "--args" ]; then
    shift
    "$@"
fi
EOF
chmod +x "$TMP_P7/fake_debugger.sh"
ROOT_ABS="$(pwd)"
DEBUG_OUT="$("$RIME" debug "$TMP_P7/native_dbg.rime" --debugger "$TMP_P7/fake_debugger.sh" -- --flag value 2>&1)"
if [[ "$DEBUG_OUT" == *"FAKE_ARGS:--args"* \
   && "$DEBUG_OUT" == *"--flag value"* \
   && "$DEBUG_OUT" == *"42"* ]]; then
    pass "rime debug builds and launches the selected debugger"
else
    fail "rime debug got [$DEBUG_OUT]"
fi
rm -rf "$TMP_P7/profile_wrap"
mkdir -p "$TMP_P7/profile_wrap"
if (cd "$TMP_P7/profile_wrap" \
    && RIME_CACHE_DIR="$TMP_P7/prof_cache" "$RIME_ABS" profile "$ROOT_ABS/tests/integration/hello.rime" >"$TMP_P7/profile_wrap/out.log" 2>&1 \
    && grep -q 'hello from rime' "$TMP_P7/profile_wrap/out.log" \
    && grep -q 'profile: wrote gmon.out' "$TMP_P7/profile_wrap/out.log" \
    && [ -f "$TMP_P7/profile_wrap/gmon.out" ]); then
    pass "rime profile builds, runs, and reports gmon.out"
else
    fail "rime profile got $(cat "$TMP_P7/profile_wrap/out.log" 2>/dev/null)"
fi
if "$RIME" --emit-asm tests/integration/arith_control.rime > "$TMP_P7/arith.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/arith.s" "$NATIVE_RT" -pthread -o "$TMP_P7/arith_native" -lm 2>/dev/null \
   && [ "$("$TMP_P7/arith_native")" = "$("$RIME" run tests/integration/arith_control.rime)" ]; then
    pass "native arith_control matches C backend"
else
    fail "native arith_control matches C backend"
fi
cat > "$TMP_P7/floats.rime" <<'EOF'
const PI: f64 = 3.5
fn half(x: f64) -> f64 {
    return x / 2.0
}
fn mix(a: i64, b: f64) -> f64 {
    return (a as f64) * b
}
pub fn main() -> i32 {
    let a: f64 = 1.5
    let b: f64 = half(a) + 2.25
    println(PI)
    println(b)
    println(mix(4, 1.25))
    let c: f32 = 0.25
    println(c + 2.0)
    println(-b)
    if b > 2.0 {
        println("gt")
    }
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/floats.rime" > "$TMP_P7/floats.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/floats.s" "$NATIVE_RT" -pthread -o "$TMP_P7/floats_native" 2>/dev/null \
   && [ "$("$TMP_P7/floats_native")" = "$("$RIME" run "$TMP_P7/floats.rime")" ]; then
    pass "native floats match C backend"
else
    fail "native floats match C backend"
fi
cat > "$TMP_P7/strs.rime" <<'EOF'
fn greet(s: str) -> str {
    println(s)
    return "from native"
}
pub fn main() -> i32 {
    let x: str = "hello str"
    if x == "hello str" {
        println(greet(x))
    }
    if x != "other" {
        println("ne")
    }
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/strs.rime" > "$TMP_P7/strs.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/strs.s" "$NATIVE_RT" -pthread -o "$TMP_P7/strs_native" 2>/dev/null \
   && [ "$("$TMP_P7/strs_native")" = "$("$RIME" run "$TMP_P7/strs.rime")" ]; then
    pass "native str values, equality and calls match C backend"
else
    fail "native str values, equality and calls match C backend"
fi
cat > "$TMP_P7/stack_args.rime" <<'EOF'
fn sum8(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64) -> i64 {
    return a + b + c + d + e + f + g + h
}
fn fsum10(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64, h: f64, i: f64, j: f64) -> f64 {
    return a + b + c + d + e + f + g + h + i + j
}
fn mixed(a: i64, b: i64, c: i64, d: i64, e: i64, s: str, g: i64) -> i64 {
    println(s)
    return a + b + c + d + e + g
}
pub fn main() -> i32 {
    println(sum8(1, 2, 3, 4, 5, 6, 7, 8))
    println(fsum10(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0))
    println(mixed(1, 2, 3, 4, 5, "mid", 6))
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/stack_args.rime" > "$TMP_P7/stack_args.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/stack_args.s" "$NATIVE_RT" -pthread -o "$TMP_P7/stack_args_native" 2>/dev/null \
   && [ "$("$TMP_P7/stack_args_native")" = "$("$RIME" run "$TMP_P7/stack_args.rime")" ]; then
    pass "native stack arguments match C backend"
else
    fail "native stack arguments match C backend"
fi
cat > "$TMP_P7/aggregates.rime" <<'EOF'
struct Point {
    x: i32
    y: i32
}
struct Pair {
    a: i64
    b: i64
}
fn make(a: i32, b: i32) -> Point {
    return Point { x: a, y: b }
}
fn sum(p: Point) -> i32 {
    return p.x + p.y
}
fn swap(p: Pair) -> Pair {
    return Pair { a: p.b, b: p.a }
}
pub fn main() -> i32 {
    let p = make(3, 4)
    println(sum(p))
    let q = swap(Pair { a: 10, b: 20 })
    println(q.a)
    println(q.b)
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/aggregates.rime" > "$TMP_P7/aggregates.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/aggregates.s" "$NATIVE_RT" -pthread -o "$TMP_P7/aggregates_native" 2>/dev/null \
   && [ "$("$TMP_P7/aggregates_native")" = "$("$RIME" run "$TMP_P7/aggregates.rime")" ]; then
    pass "native aggregate arguments and returns match C backend"
else
    fail "native aggregate arguments and returns match C backend"
fi
cat > "$TMP_P7/aggregate_payloads.rime" <<'EOF'
pub struct Pair {
    pub x: i32
    pub y: i32
}
pub struct Big {
    pub a: i64
    pub b: i64
    pub c: i64
}
fn sum_pair(p: Pair) -> i32 {
    return p.x + p.y
}
fn sum_big(b: Big) -> i64 {
    return b.a + b.b + b.c
}
fn make_pair(x: i32, y: i32) -> Pair {
    return Pair { x: x, y: y }
}
fn make_big(a: i64, b: i64, c: i64) -> Big {
    return Big { a: a, b: b, c: c }
}
fn many_agg(p: Pair, b: Big, n: i64, q: Pair, m: i64) -> i64 {
    let ps = (p.x + p.y) as i64
    let qs = (q.x + q.y) as i64
    return ps + b.a + b.b + b.c + n + qs + m
}
fn producer(ch: Channel<Pair>) {
    ch.send(Pair { x: 10, y: 20 })
    ch.send(Pair { x: 30, y: 40 })
    ch.close()
}
fn big_producer(ch: Channel<Big>) {
    ch.send(Big { a: 100, b: 200, c: 300 })
    ch.close()
}
pub fn main() -> i32 {
    scope s {
        let t1 = s.spawn(sum_pair(Pair { x: 3, y: 4 }))
        let t2 = s.spawn(make_pair(5, 6))
        let t3 = s.spawn(sum_big(Big { a: 1, b: 2, c: 3 }))
        let t4 = s.spawn(make_big(7, 8, 9))
        println(t1.join())
        println(t2.join().x)
        println(t3.join())
        println(t4.join().c)
    }
    let ch = channel<Pair>(2)
    scope s2 {
        s2.spawn(producer(ch))
        match ch.recv() {
            Some(p) => println(p.x + p.y)
            None => println(-1)
        }
        match ch.recv() {
            Some(p) => println(p.x * p.y)
            None => println(-1)
        }
    }
    let bch = channel<Big>(1)
    scope s3 {
        s3.spawn(big_producer(bch))
        match bch.recv() {
            Some(b) => println(b.a + b.b + b.c)
            None => println(-1)
        }
    }
    var v = vec<Pair>(4)
    v.push(Pair { x: 1, y: 2 })
    v.push(Pair { x: 3, y: 4 })
    println(v[0].x)
    println(v[1].y)
    println(v.len())
    v.set(1, Pair { x: 8, y: 9 })
    println(v[1].x + v[1].y)
    let vb = vec<Big>(2)
    vb.push(Big { a: 5, b: 6, c: 7 })
    println(vb[0].b)
    let m = map<Pair, Pair>(2)
    m.insert(Pair { x: 1, y: 2 }, Pair { x: 3, y: 4 })
    println(m.contains(Pair { x: 1, y: 2 }))
    match m.get(Pair { x: 1, y: 2 }) {
        Some(p) => println(p.y)
        None => println(-1)
    }
    println(m.remove(Pair { x: 1, y: 2 }))
    println(m.len())
    let mb = map<Pair, Big>(2)
    mb.insert(Pair { x: 2, y: 3 }, Big { a: 4, b: 5, c: 6 })
    match mb.get(Pair { x: 2, y: 3 }) {
        Some(b) => println(b.c)
        None => println(-1)
    }
    println(many_agg(Pair { x: 1, y: 2 }, Big { a: 3, b: 4, c: 5 }, 6, Pair { x: 7, y: 8 }, 9))
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/aggregate_payloads.rime" > "$TMP_P7/aggregate_payloads.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/aggregate_payloads.s" "$NATIVE_RT" -pthread -o "$TMP_P7/aggregate_payloads_native" 2>/dev/null \
   && [ "$("$TMP_P7/aggregate_payloads_native")" = "$("$RIME" run "$TMP_P7/aggregate_payloads.rime")" ]; then
    pass "native aggregate spawn, join, channel, vec and map payloads match C backend"
else
    fail "native aggregate spawn, join, channel, vec and map payloads match C backend"
fi
cat > "$TMP_P7/native_robustness.rime" <<'EOF'
pub struct Named {
    pub name: str
    pub age: i32
}
pub struct Outer {
    pub inner: Named
    pub flag: bool
}
pub struct Label {
    pub text: cstr
    pub state: State
}
pub enum State {
    Idle
    Running
}
fn get_name(n: Named) -> str {
    return n.name
}
fn get_inner(name: str, age: i32) -> Named {
    let o = Outer { inner: Named { name: name, age: age }, flag: true }
    return o.inner
}
fn result_unit_ok(ok: bool) -> Result<(), i32> {
    if ok {
        return Ok(())
    }
    return Err(7)
}
fn result_unit_err(ok: bool) -> Result<i32, ()> {
    if ok {
        return Ok(5)
    }
    return Err(())
}
fn show_result_unit_arg(r: Result<(), i32>) {
    match r {
        Ok(_) => println(11)
        Err(e) => println(e)
    }
}
pub fn main() -> i32 {
    let n = Named { name: "projected", age: 3 }
    println(get_name(n))
    let got = get_inner("nested", 4)
    println(got.name)
    println(got.age)
    let label = Label { text: "cstr", state: State.Running }
    println(label.text)
    println(label.state)

    let out = region r {
        let ps = r.alloc("hello")
        println(ps.read())
        let pe = r.alloc(State.Running)
        println(pe.read())
        pe.write(State.Idle)
        println(pe.read())
        let po = r.alloc(Some(9))
        po.write(None)
        match po.read() {
            Some(v) => println(v)
            None => println(0)
        }
        0
    }
    println(out)

    match result_unit_ok(true) {
        Ok(_) => println(1)
        Err(e) => println(e)
    }
    match result_unit_ok(false) {
        Ok(_) => println(2)
        Err(e) => println(e)
    }
    match result_unit_err(true) {
        Ok(v) => println(v)
        Err(_) => println(0)
    }
    match result_unit_err(false) {
        Ok(v) => println(v)
        Err(_) => println(9)
    }
    show_result_unit_arg(Ok(()))
    show_result_unit_arg(Err(4))

    let v = vec<i32>(2)
    v.push(3)
    let v2 = v as Vec<i32>
    println(v2[0])
    let s = "abc"
    let s2 = s as str
    println(s2)
    let c: cstr = "abc"
    let c2 = c as cstr
    println(c2)
    let m = map<str, i32>(2)
    m.insert("a", 7)
    let m2 = m as Map<str, i32>
    println(m2.len())
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/native_robustness.rime" > "$TMP_P7/native_robustness.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/native_robustness.s" "$NATIVE_RT" -pthread -o "$TMP_P7/native_robustness_native" 2>/dev/null \
   && [ "$("$TMP_P7/native_robustness_native")" = "$("$RIME" run "$TMP_P7/native_robustness.rime")" ]; then
    pass "native robustness fixes match C backend"
else
    fail "native robustness fixes match C backend"
fi
cat > "$TMP_P7/native_pointer_smoke.rime" <<'EOF'
fn add(a: i32, b: i32) -> i32 { return a + b }
pub fn main() -> i32 {
    let f = add as fn(i32, i32) -> i32
    let v = vec<i32>(1)
    v.push(5)
    println(f)
    println(v)
    return 0
}
EOF
if "$RIME" run "$TMP_P7/native_pointer_smoke.rime" --native 2>"$TMP_P7/native_pointer_smoke.err" >"$TMP_P7/native_pointer_smoke.out" \
   && ! grep -q 'falling back to C99 backend' "$TMP_P7/native_pointer_smoke.err" \
   && [ "$(wc -l < "$TMP_P7/native_pointer_smoke.out")" -eq 2 ] \
   && ! grep -vEq '^-?[0-9]+$' "$TMP_P7/native_pointer_smoke.out" \
   && "$RIME" run "$TMP_P7/native_pointer_smoke.rime" --no-native >/dev/null 2>&1; then
    pass "native function pointer and handle printing run without fallback"
else
    fail "native function pointer and handle printing run without fallback"
fi
if "$RIME" --emit-asm tests/integration/adts_match.rime > "$TMP_P7/adts.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/adts.s" "$NATIVE_RT" -pthread -o "$TMP_P7/adts_native" 2>/dev/null \
   && [ "$("$TMP_P7/adts_native")" = "$("$RIME" run tests/integration/adts_match.rime)" ]; then
    pass "native adts_match matches C backend"
else
    fail "native adts_match matches C backend"
fi
cat > "$TMP_P7/big_aggregates.rime" <<'EOF'
struct Big {
    a: i64
    b: i64
    c: i64
}
fn make(a: i64, b: i64, c: i64) -> Big {
    return Big { a: a, b: b, c: c }
}
fn total(x: Big) -> i64 {
    return x.a + x.b + x.c
}
fn bump(x: Big, d: i64) -> Big {
    return Big { a: x.a + d, b: x.b + d, c: x.c + d }
}
fn combine(x: Big, d: i64, e: i64, f: i64, g: i64, h: i64, i: i64) -> i64 {
    return x.a + x.b + x.c + d + e + f + g + h + i
}
pub fn main() -> i32 {
    let b = make(1, 2, 3)
    println(total(b))
    let c = bump(b, 10)
    println(c.a)
    println(c.b)
    println(c.c)
    println(total(c))
    println(combine(b, 4, 5, 6, 7, 8, 9))
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/big_aggregates.rime" > "$TMP_P7/big_aggregates.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/big_aggregates.s" "$NATIVE_RT" -pthread -o "$TMP_P7/big_aggregates_native" 2>/dev/null \
   && [ "$("$TMP_P7/big_aggregates_native")" = "$("$RIME" run "$TMP_P7/big_aggregates.rime")" ]; then
    pass "native large aggregate arguments and returns match C backend"
else
    fail "native large aggregate arguments and returns match C backend"
fi
cat > "$TMP_P7/inout.rime" <<'EOF'
struct Vec2 {
    x: i32
    y: i32
}
fn translate(inout p: Vec2, dx: i32, dy: i32) {
    p.x += dx
    p.y += dy
}
fn bump(inout v: i32) {
    v += 1
}
pub fn main() -> i32 {
    var p = Vec2 { x: 1, y: 2 }
    translate(inout p, 5, -1)
    println(p.x)
    println(p.y)
    var n = 41
    bump(inout n)
    println(n)
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/inout.rime" > "$TMP_P7/inout.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/inout.s" "$NATIVE_RT" -pthread -o "$TMP_P7/inout_native" 2>/dev/null \
   && [ "$("$TMP_P7/inout_native")" = "$("$RIME" run "$TMP_P7/inout.rime")" ]; then
    pass "native inout parameters match C backend"
else
    fail "native inout parameters match C backend"
fi
for t in structs_enums generics_traits option_result_try modules_stdlib ownership_disjoint regions_drop channel_atomic scope_spawn async_await lazy_async file_io string_dynamic vec_core; do
    if "$RIME" --emit-asm "tests/integration/$t.rime" > "$TMP_P7/$t.s" 2>/dev/null \
       && "${CC:-cc}" "$TMP_P7/$t.s" "$NATIVE_RT" -pthread -o "$TMP_P7/${t}_native" 2>/dev/null \
       && [ "$("$TMP_P7/${t}_native")" = "$("$RIME" run "tests/integration/$t.rime")" ]; then
        pass "native $t matches C backend"
    else
        fail "native $t matches C backend"
    fi
done
cat > "$TMP_P7/mixed_fields.rime" <<'EOF'
struct Mixed {
    a: i64
    b: f64
}
struct Named {
    id: i64
    name: str
}
fn mk(a: i64, b: f64) -> Mixed {
    return Mixed { a: a, b: b }
}
fn getb(m: Mixed) -> f64 {
    return m.b
}
fn geta(m: Mixed) -> i64 {
    return m.a
}
fn nam(id: i64, name: str) -> Named {
    return Named { id: id, name: name }
}
fn ids(n: Named) -> i64 {
    return n.id
}
pub fn main() -> i32 {
    let m = mk(7, 2.5)
    println(m.a)
    println(m.b)
    println(geta(m))
    println(getb(m))
    let n = nam(5, "bob")
    println(n.id)
    println(ids(n))
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP_P7/mixed_fields.rime" > "$TMP_P7/mixed_fields.s" 2>/dev/null \
   && "${CC:-cc}" "$TMP_P7/mixed_fields.s" "$NATIVE_RT" -pthread -o "$TMP_P7/mixed_fields_native" 2>/dev/null \
   && [ "$("$TMP_P7/mixed_fields_native")" = "$("$RIME" run "$TMP_P7/mixed_fields.rime")" ]; then
    pass "native aggregate fields of float and str match C backend"
else
    fail "native aggregate fields of float and str match C backend"
fi

echo "=== Native backend driver checks ==="
if [ "$("$RIME" run tests/integration/arith_control.rime --native)" = "$("$RIME" run tests/integration/arith_control.rime)" ]; then
    pass "native driver run matches C backend"
else
    fail "native driver run matches C backend"
fi
if "$RIME" build tests/integration/channel_atomic.rime --native -o "$TMP_P7/native_bin" 2>/dev/null \
   && [ "$("$TMP_P7/native_bin")" = "$("$RIME" run tests/integration/channel_atomic.rime)" ]; then
    pass "native driver build produces matching binary"
else
    fail "native driver build produces matching binary"
fi
native_drv_ok=1
for f in tests/integration/*.rime; do
    if [ "$("$RIME" run "$f" --native)" != "$("$RIME" run "$f")" ]; then
        native_drv_ok=0
        break
    fi
done
if [ "$native_drv_ok" -eq 1 ]; then
    pass "native driver run matches C backend on all integration programs"
else
    fail "native driver run matches C backend on all integration programs"
fi
native_ex_ok=1
for f in examples/*.rime; do
    if [ "$("$RIME" run "$f" --native)" != "$("$RIME" run "$f")" ]; then
        native_ex_ok=0
        break
    fi
done
if [ "$native_ex_ok" -eq 1 ]; then
    pass "native driver run matches C backend on all examples"
else
    fail "native driver run matches C backend on all examples"
fi
if "$RIME" run tests/integration/hello.rime --native --stats 2>"$TMP_P7/native_stats.txt" >/dev/null \
   && grep -q '^stats: ' "$TMP_P7/native_stats.txt"; then
    pass "native driver prints stats"
else
    fail "native driver prints stats"
fi
if "$RIME" build tests/integration/hello.rime --native --lib 2>/dev/null; then
    fail "native driver rejects library mode"
else
    pass "native driver rejects library mode"
fi
cat > "$TMP_P7/native_str_float.rime" <<'RIME_EOF'
pub fn main() -> i32 {
    let a = "a"
    let b = "b"
    println(a < b)
    let x: f64 = 5.5
    let y: f64 = 2.0
    println(x % y)
    return 0
}
RIME_EOF
native_str_float_rc=0
"$RIME" run "$TMP_P7/native_str_float.rime" --native 2>"$TMP_P7/native_str_float.err" >"$TMP_P7/native_str_float.out" \
    || native_str_float_rc=$?
if [ "$native_str_float_rc" -eq 0 ] \
   && [ "$(cat "$TMP_P7/native_str_float.out")" = $'true\n1.5' ] \
   && ! grep -q 'falling back to C99 backend' "$TMP_P7/native_str_float.err"; then
    pass "native driver handles string ordering and float remainder without fallback"
else
    fail "native driver handles string ordering and float remainder without fallback"
fi

echo "=== Strict C portability checks ==="
echo "=== CLI argv and stdin tests ==="
ARGS_OUT="$($RIME run tests/integration/cli_args.rime -- alpha beta)"
if [ "$ARGS_OUT" = $'3\nalpha\nnone\nnone\nalpha\nbeta' ]; then
    pass "run forwards program arguments after --"
else
    fail "run forwards program arguments after -- (got [$ARGS_OUT])"
fi
ARGS_NATIVE_OUT="$($RIME run tests/integration/cli_args.rime --native -- alpha beta)"
if [ "$ARGS_NATIVE_OUT" = "$ARGS_OUT" ]; then
    pass "native run forwards program arguments after --"
else
    fail "native run forwards program arguments after -- (got [$ARGS_NATIVE_OUT])"
fi
if "$RIME" build tests/integration/cli_args.rime -- alpha 2>/dev/null; then
    fail "build rejects program arguments after --"
else
    pass "build rejects program arguments after --"
fi
cat > "$TMP_P7/stdin_lines.rime" <<'RIME_EOF'
pub fn main() -> i32 {
    var more = true
    while more {
        match read_line() {
            Some(line) => println(line)
            None => more = false
        }
    }
    return 0
}
RIME_EOF
STDIN_EXPECTED=$'one\ntwo\n\nthree'
STDIN_INPUT=$'one\ntwo\r\n\nthree'
STDIN_OUT="$(printf '%s' "$STDIN_INPUT" | "$RIME" run "$TMP_P7/stdin_lines.rime")"
if [ "$STDIN_OUT" = "$STDIN_EXPECTED" ]; then
    pass "read_line strips newlines and CR and reports EOF"
else
    fail "read_line strips newlines and CR and reports EOF (got [$STDIN_OUT])"
fi
STDIN_NATIVE_OUT="$(printf '%s' "$STDIN_INPUT" | "$RIME" run "$TMP_P7/stdin_lines.rime" --native)"
if [ "$STDIN_NATIVE_OUT" = "$STDIN_EXPECTED" ]; then
    pass "native read_line matches C backend"
else
    fail "native read_line matches C backend (got [$STDIN_NATIVE_OUT])"
fi
cat > "$TMP_P7/stdin_all.rime" <<'RIME_EOF'
pub fn main() -> i32 {
    let all = read_all()
    println(all)
    return 0
}
RIME_EOF
STDIN_ALL_OUT="$(printf 'a\nb\nc' | "$RIME" run "$TMP_P7/stdin_all.rime")"
if [ "$STDIN_ALL_OUT" = $'a\nb\nc' ]; then
    pass "read_all returns all stdin"
else
    fail "read_all returns all stdin (got [$STDIN_ALL_OUT])"
fi
STDIN_ALL_NATIVE_OUT="$(printf 'a\nb\nc' | "$RIME" run "$TMP_P7/stdin_all.rime" --native)"
if [ "$STDIN_ALL_NATIVE_OUT" = $'a\nb\nc' ]; then
    pass "native read_all matches C backend"
else
    fail "native read_all matches C backend (got [$STDIN_ALL_NATIVE_OUT])"
fi
STDIN_EMPTY_OUT="$(printf '' | "$RIME" run "$TMP_P7/stdin_lines.rime")"
if [ -z "$STDIN_EMPTY_OUT" ]; then
    pass "read_line returns None on empty stdin"
else
    fail "read_line returns None on empty stdin (got [$STDIN_EMPTY_OUT])"
fi

echo "=== File IO tests ==="
cat > "$TMP_P7/file_cli.rime" <<'RIME_EOF'
pub fn main(args: Args) -> i32 {
    match args.get(1) {
        Some(path) => {
            let f = file_open(path, "wb")
            if !f.is_open() {
                println("open-failed")
                return 1
            }
            let wrote = f.write("line1\nline2\n")
            f.close()
            println(wrote)
            let r = file_open(path, "rb")
            match r.read_line() {
                Some(line) => println(line)
                None => println("eof")
            }
            let rest = r.read_all()
            print(rest)
            r.close()
            return 0
        }
        None => {
            println("no-path")
            return 1
        }
    }
}
RIME_EOF
FILE_CLI_PATH="$TMP_P7/file_cli_output.txt"
FILE_CLI_OUT="$("$RIME" run "$TMP_P7/file_cli.rime" -- "$FILE_CLI_PATH")"
if [ "$FILE_CLI_OUT" = $'true\nline1\nline2' ] \
   && [ "$(cat "$FILE_CLI_PATH")" = $'line1\nline2' ]; then
    pass "file handle writes and reads via argv path"
else
    fail "file handle writes and reads via argv path (got [$FILE_CLI_OUT])"
fi
FILE_CLI_NATIVE_OUT="$("$RIME" run "$TMP_P7/file_cli.rime" --native -- "$FILE_CLI_PATH")"
if [ "$FILE_CLI_NATIVE_OUT" = "$FILE_CLI_OUT" ] \
   && [ "$(cat "$FILE_CLI_PATH")" = $'line1\nline2' ]; then
    pass "native file handle matches C backend"
else
    fail "native file handle matches C backend (got [$FILE_CLI_NATIVE_OUT])"
fi
cat > "$TMP_P7/file_scope_close.rime" <<'RIME_EOF'
pub fn main(args: Args) -> i32 {
    match args.get(1) {
        Some(path) => {
            {
                let f = file_open(path, "wb")
                println(f.write("auto-closed\n"))
            }
            println("after-scope")
            return 0
        }
        None => {
            return 1
        }
    }
}
RIME_EOF
FILE_SCOPE_PATH="$TMP_P7/file_scope_output.txt"
FILE_SCOPE_OUT="$("$RIME" run "$TMP_P7/file_scope_close.rime" -- "$FILE_SCOPE_PATH")"
if [ "$FILE_SCOPE_OUT" = $'true\nafter-scope' ] \
   && [ "$(cat "$FILE_SCOPE_PATH")" = "auto-closed" ]; then
    pass "file handle closes automatically at scope exit"
else
    fail "file handle closes automatically at scope exit (got [$FILE_SCOPE_OUT])"
fi
FILE_SCOPE_NATIVE_OUT="$("$RIME" run "$TMP_P7/file_scope_close.rime" --native -- "$FILE_SCOPE_PATH")"
if [ "$FILE_SCOPE_NATIVE_OUT" = "$FILE_SCOPE_OUT" ] \
   && [ "$(cat "$FILE_SCOPE_PATH")" = "auto-closed" ]; then
    pass "native file handle auto-close matches C backend"
else
    fail "native file handle auto-close matches C backend (got [$FILE_SCOPE_NATIVE_OUT])"
fi

if "$RIME" --emit-c "$TMP_P7/file_cli.rime" > "$TMP_P7/file_cli.c" 2>/dev/null \
   && gcc -std=c99 -Wall -Wextra -pedantic -Werror "$TMP_P7/file_cli.c" \
          -o "$TMP_P7/file_cli_strict" 2>/dev/null \
   && [ "$("$TMP_P7/file_cli_strict" "$TMP_P7/file_cli_strict.txt")" = $'true\nline1\nline2' ]; then
    pass "strict C (gcc -pedantic -Werror) file runtime"
else
    fail "strict C (gcc -pedantic -Werror) file runtime"
fi

echo "=== Dynamic String tests ==="
cat > "$TMP_P7/string_cli.rime" <<'RIME_EOF'
pub fn main(args: Args) -> i32 {
    let s = string_from("args:")
    var i: i64 = 1
    while i < args.len() {
        match args.get(i) {
            Some(part) => {
                s.push("[")
                s.push(part)
                s.push("]")
            }
            None => {}
        }
        i = i + 1
    }
    println(s.len())
    println(s.as_str())
    return 0
}
RIME_EOF
STRING_CLI_OUT="$("$RIME" run "$TMP_P7/string_cli.rime" -- alpha beta)"
if [ "$STRING_CLI_OUT" = $'18\nargs:[alpha][beta]' ]; then
    pass "dynamic string builds from argv"
else
    fail "dynamic string builds from argv (got [$STRING_CLI_OUT])"
fi
STRING_CLI_NATIVE_OUT="$("$RIME" run "$TMP_P7/string_cli.rime" --native -- alpha beta)"
if [ "$STRING_CLI_NATIVE_OUT" = "$STRING_CLI_OUT" ]; then
    pass "native dynamic string matches C backend"
else
    fail "native dynamic string matches C backend (got [$STRING_CLI_NATIVE_OUT])"
fi
if "$RIME" --emit-c "$TMP_P7/string_cli.rime" > "$TMP_P7/string_cli.c" 2>/dev/null \
   && gcc -std=c99 -Wall -Wextra -pedantic -Werror "$TMP_P7/string_cli.c" \
          -o "$TMP_P7/string_cli_strict" 2>/dev/null \
   && [ "$("$TMP_P7/string_cli_strict" alpha beta)" = $'18\nargs:[alpha][beta]' ]; then
    pass "strict C (gcc -pedantic -Werror) string runtime"
else
    fail "strict C (gcc -pedantic -Werror) string runtime"
fi

if "$RIME" --emit-c "$TMP_P7/stdin_lines.rime" > "$TMP_P7/stdin_lines.c" 2>/dev/null \
   && gcc -std=c99 -Wall -Wextra -pedantic -Werror "$TMP_P7/stdin_lines.c" \
          -o "$TMP_P7/stdin_lines_strict" 2>/dev/null \
   && [ "$(printf 'x\ny\n' | "$TMP_P7/stdin_lines_strict")" = $'x\ny' ]; then
    pass "strict C (gcc -pedantic -Werror) stdin runtime"
else
    fail "strict C (gcc -pedantic -Werror) stdin runtime"
fi

for t in hello arith_control channel_atomic scope_spawn async_await lazy_async native_io_threads modules_stdlib cli_args file_io string_dynamic match_cleanup str_slice str_find str_methods str_prefix str_trim_parse http_parse http_server http_keepalive http_pipeline json_parse json_array json_unescape json_build std_io stdlib_os stdlib_breadth vec_dynamic vec_stdlib vec_core map_basic map_stdlib container_drop slice_lifetime mod_ns_main; do
    "$RIME" --emit-c "tests/integration/$t.rime" > "$TMP_P7/${t}_strict.c" 2>/dev/null
    if "${CC:-cc}" -std=c99 -Wall -Wextra -pedantic -Werror "$TMP_P7/${t}_strict.c" \
           -o "$TMP_P7/${t}_strict_cc" -pthread -lm 2>/dev/null \
       && [ "$("$TMP_P7/${t}_strict_cc")" = "$("$RIME" run "tests/integration/$t.rime")" ]; then
        pass "strict C (${CC:-cc} -pedantic -Werror) $t"
    else
        fail "strict C (${CC:-cc} -pedantic -Werror) $t"
    fi
    if command -v clang >/dev/null 2>&1; then
        if clang -std=c99 -Wall -Wextra -pedantic -Werror "$TMP_P7/${t}_strict.c" \
               -o "$TMP_P7/${t}_strict_clang" -pthread -lm 2>/dev/null \
           && [ "$("$TMP_P7/${t}_strict_clang")" = "$("$RIME" run "tests/integration/$t.rime")" ]; then
            pass "strict C (clang -pedantic -Werror) $t"
        else
            fail "strict C (clang -pedantic -Werror) $t"
        fi
    fi
done

echo "=== Scheduler modes (opt-in) ==="
run_scheduler() {
    local name="$1"
    local file="$2"
    local expected="$3"
    shift 3
    local out
    if command -v timeout >/dev/null 2>&1; then
        if ! out="$(timeout 60 "$RIME" run "$file" "$@" 2>&1)"; then
            fail "$name exited non-zero or timed out: $out"
            return
        fi
    else
        if ! out="$("$RIME" run "$file" "$@" 2>&1)"; then
            fail "$name exited non-zero: $out"
            return
        fi
    fi
    if [[ "$out" == "$expected" ]]; then
        pass "$name"
    else
        fail "$name expected [$expected], got [$out]"
    fi
}

SCOPE_SPAWN_EXPECTED=$'45150\n33\n77\nfalse\ntrue'
CHANNEL_ATOMIC_EXPECTED=$'210\n4000'
STRESS_EXPECTED=$'2001000\n20000'
ASYNC_AWAIT_EXPECTED=$'42\n20\nasync unit\n42\n7\n33'
LAZY_ASYNC_EXPECTED=$'made\n2\n20\n1\n10\ndone'
BLOCKING_EXPECTED=$'1\n7'
SCHED_ASYNC_EXPECTED=$'42'

run_scheduler "scope_spawn --scheduler=coop" tests/integration/scope_spawn.rime "$SCOPE_SPAWN_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "channel_atomic --scheduler=coop" tests/integration/channel_atomic.rime "$CHANNEL_ATOMIC_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "scope_spawn --scheduler=workers --workers=1" tests/integration/scope_spawn.rime "$SCOPE_SPAWN_EXPECTED" --scheduler=workers --workers=1
run_scheduler "channel_atomic --scheduler=workers --workers=1" tests/integration/channel_atomic.rime "$CHANNEL_ATOMIC_EXPECTED" --scheduler=workers --workers=1
run_scheduler "scope_spawn --scheduler=workers --workers=2" tests/integration/scope_spawn.rime "$SCOPE_SPAWN_EXPECTED" --scheduler=workers --workers=2
run_scheduler "channel_atomic --scheduler=workers --workers=2" tests/integration/channel_atomic.rime "$CHANNEL_ATOMIC_EXPECTED" --scheduler=workers --workers=2
run_scheduler "async_await --scheduler=coop" tests/integration/async_await.rime "$ASYNC_AWAIT_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "async_await --scheduler=workers --workers=1" tests/integration/async_await.rime "$ASYNC_AWAIT_EXPECTED" --scheduler=workers --workers=1
run_scheduler "lazy_async --scheduler=coop" tests/integration/lazy_async.rime "$LAZY_ASYNC_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "lazy_async --scheduler=workers --workers=1" tests/integration/lazy_async.rime "$LAZY_ASYNC_EXPECTED" --scheduler=workers --workers=1

if SCHED_NATIVE_OUT="$(timeout 60 "$RIME" run tests/scheduler_async.rime --native --scheduler=coop --scheduler-seed=1 2>&1)" \
   && [[ "$SCHED_NATIVE_OUT" == "42" ]] \
   && [[ "$SCHED_NATIVE_OUT" != *"portable C99 runtime"* ]]; then
    pass "scheduler with --native uses the shared native scheduler"
else
    fail "scheduler with --native got [$SCHED_NATIVE_OUT]"
fi
if SCHED_FALLBACK_OUT="$(timeout 60 "$RIME" run tests/scheduler_blocking.rime --native --scheduler=coop --scheduler-seed=1 2>&1)" \
   && [[ "$SCHED_FALLBACK_OUT" == *"note: --scheduler=coop with blocking I/O uses the portable C99 runtime; --native codegen is disabled"* ]] \
   && [[ "$SCHED_FALLBACK_OUT" == *$'1\n7'* ]]; then
    pass "scheduler with --native falls back to C99 for blocking I/O"
else
    fail "scheduler with --native blocking fallback got [$SCHED_FALLBACK_OUT]"
fi
run_scheduler "scheduler async await --scheduler=coop" tests/scheduler_async.rime "$SCHED_ASYNC_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "scheduler async await --scheduler=workers --workers=1" tests/scheduler_async.rime "$SCHED_ASYNC_EXPECTED" --scheduler=workers --workers=1
run_scheduler "scheduler blocking accept --scheduler=coop" tests/scheduler_blocking.rime "$BLOCKING_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "scheduler blocking accept --scheduler=workers --workers=1" tests/scheduler_blocking.rime "$BLOCKING_EXPECTED" --scheduler=workers --workers=1
run_scheduler "scheduler blocking accept --scheduler=workers --workers=2" tests/scheduler_blocking.rime "$BLOCKING_EXPECTED" --scheduler=workers --workers=2

run_scheduler "scheduler stress --scheduler=coop --scheduler-seed=1" tests/scheduler_stress.rime "$STRESS_EXPECTED" --scheduler=coop --scheduler-seed=1
run_scheduler "scheduler stress --scheduler=coop --scheduler-seed=42" tests/scheduler_stress.rime "$STRESS_EXPECTED" --scheduler=coop --scheduler-seed=42
run_scheduler "scheduler stress --scheduler=workers --workers=1" tests/scheduler_stress.rime "$STRESS_EXPECTED" --scheduler=workers --workers=1
run_scheduler "scheduler stress --scheduler=workers --workers=2" tests/scheduler_stress.rime "$STRESS_EXPECTED" --scheduler=workers --workers=2
run_scheduler "scheduler stress --scheduler=workers --workers=4" tests/scheduler_stress.rime "$STRESS_EXPECTED" --scheduler=workers --workers=4

STRESS_DET_A="$("$RIME" run tests/scheduler_stress.rime --scheduler=coop --scheduler-seed=777 2>&1)"
STRESS_DET_B="$("$RIME" run tests/scheduler_stress.rime --scheduler=coop --scheduler-seed=777 2>&1)"
if [[ "$STRESS_DET_A" == "$STRESS_EXPECTED" && "$STRESS_DET_A" == "$STRESS_DET_B" ]]; then
    pass "scheduler deterministic seed repeats exact output"
else
    fail "scheduler deterministic seed repeats exact output (first [$STRESS_DET_A], second [$STRESS_DET_B])"
fi

if SCHED_CONF_OUT="$(RIME_REQUIRE_NATIVE_SCHEDULER=1 bash tests/scheduler_conformance.sh "$RIME" 2>&1)"; then
    pass "scheduler conformance suite (C99/native, pthread/coop/workers)"
else
    fail "scheduler conformance suite: $SCHED_CONF_OUT"
fi

echo "=== Summary: $PASS passed, $FAIL failed ==="
[[ "$FAIL" -eq 0 ]]
