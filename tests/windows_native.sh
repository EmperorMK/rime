#!/usr/bin/env bash
# Runs every runnable integration program with the native backend on Windows
# (MSYS2) and compares stdout/exit status with the portable C99 backend.
# Usage: bash tests/windows_native.sh [path-to-rime]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

RIME="${1:-${RIME:-./build/rime}}"
if [ ! -x "$RIME" ]; then
    echo "error: $RIME not found; build it first with 'make -j1'" >&2
    exit 1
fi

case "$(uname -s 2>/dev/null || echo unknown)" in
    MINGW*|MSYS*|CYGWIN*) ;;
    *)
        echo "SKIP: native Windows checks require Windows/MSYS2 (host $(uname -s 2>/dev/null || echo unknown))"
        exit 0
        ;;
esac

TMP="$(mktemp -d "${TMPDIR:-/tmp}/rime_windows_native_XXXXXX")"
export RIME_CACHE_DIR="$TMP/cache"
SERVER_PID=""

stop_server() {
    if [ -n "$SERVER_PID" ]; then
        kill "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
        SERVER_PID=""
    fi
}
cleanup() {
    stop_server
    rm -rf "$TMP"
}
trap cleanup EXIT

PASS=0
FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
skip() { echo "  SKIP: $1"; }

TIMEOUT_BIN=""
if command -v timeout >/dev/null 2>&1; then
    TIMEOUT_BIN=timeout
elif command -v gtimeout >/dev/null 2>&1; then
    TIMEOUT_BIN=gtimeout
fi
to_run() {
    if [ -n "$TIMEOUT_BIN" ]; then
        "$TIMEOUT_BIN" 30 "$@"
    else
        "$@"
    fi
}

HAVE_PYTHON=0
if command -v python3 >/dev/null 2>&1; then
    HAVE_PYTHON=1
fi

# TLS is optional: use the MSYS2 OpenSSL libraries when available.
HAVE_TLS=0
if command -v gcc >/dev/null 2>&1 && command -v openssl >/dev/null 2>&1; then
    if printf 'int main(void){return 0;}\n' \
       | gcc -x c - -lssl -lcrypto -o "$TMP/tlscheck" >/dev/null 2>&1; then
        HAVE_TLS=1
    fi
fi
if [ "$HAVE_TLS" = 1 ]; then
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$TMP/k.pem" \
        -out "$TMP/c.pem" -days 1 -subj /CN=localhost >/dev/null 2>&1 || HAVE_TLS=0
fi

start_echo_server() {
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
    SERVER_PID=$!
    sleep 0.5
}

start_http_server() {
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
    SERVER_PID=$!
    sleep 0.5
}

start_tls_server() {
    local port="$1"
    openssl s_server -quiet -accept "$port" -cert "$TMP/c.pem" -key "$TMP/k.pem" \
        -www >/dev/null 2>&1 &
    SERVER_PID=$!
    sleep 0.5
}

CASES=()
for f in tests/integration/*.rime; do
    if grep -qE '^[[:space:]]*(pub[[:space:]]+)?(async[[:space:]]+)?fn[[:space:]]+main[[:space:]]*\(' "$f"; then
        CASES+=("$(basename "$f" .rime)")
    fi
done

# Every runnable program must emit native COFF assembly on Windows.
CODEGEN_FAIL=0
for t in "${CASES[@]}"; do
    if ! "$RIME" --emit-asm "tests/integration/$t.rime" --native \
           >/dev/null 2>"$TMP/codegen_$t.err"; then
        fail "codegen windows: $t ($(tail -1 "$TMP/codegen_$t.err"))"
        CODEGEN_FAIL=$((CODEGEN_FAIL + 1))
    fi
done
if [ "$CODEGEN_FAIL" -eq 0 ]; then
    pass "all ${#CASES[@]} runnable integration programs emit native Windows assembly"
fi

run_cmd() {
    local envkv="$1"
    shift
    if [ -n "$envkv" ]; then
        if [ -n "$TIMEOUT_BIN" ]; then
            env "$envkv" "$TIMEOUT_BIN" 30 "$@"
        else
            env "$envkv" "$@"
        fi
    else
        to_run "$@"
    fi
}

RUN_RC=0
run_expected() {
    local f="$1" input="$2" envkv="$3" out="$4" err="$5"
    set +e
    printf "%b" "$input" | run_cmd "$envkv" "$RIME" run "$f" --no-native >"$out" 2>"$err"
    RUN_RC=$?
    set -e
}

run_native() {
    local f="$1" input="$2" envkv="$3" out="$4" err="$5"
    local bin="$TMP/nat_bin"
    rm -f "$bin" "$bin.exe"
    set +e
    "$RIME" build "$f" --native -o "$bin" >"$out" 2>"$err"
    local build_rc=$?
    if [ "$build_rc" -eq 0 ]; then
        local run_bin="$bin"
        if [ -f "$bin.exe" ]; then run_bin="$bin.exe"; fi
        printf "%b" "$input" | run_cmd "$envkv" "$run_bin" >>"$out" 2>>"$err"
        RUN_RC=$?
    else
        RUN_RC=$build_rc
    fi
    set -e
}

for t in "${CASES[@]}"; do
    f="tests/integration/$t.rime"
    input=""
    envkv=""
    server=""
    case "$t" in
        extern_cstr) envkv="RIME_CSTR_TEST=hello" ;;
        stdlib_os)   envkv="RIME_OS_TEST_ENV=from-env" ;;
        std_io)      input='first\nsecond\nthird\nremaining' ;;
        tcp_echo|http_get)
            if [ "$HAVE_PYTHON" != 1 ]; then
                skip "$t (python3 not available for the test server)"
                continue
            fi
            if [ "$t" = "tcp_echo" ]; then server=echo; else server=http; fi
            ;;
        tls_self)
            if [ "$HAVE_TLS" != 1 ]; then
                skip "$t (TLS development libraries not available)"
                continue
            fi
            server="tls 43123"
            ;;
        https_self)
            if [ "$HAVE_TLS" != 1 ]; then
                skip "$t (TLS development libraries not available)"
                continue
            fi
            server="tls 43124"
            ;;
        tls_server)
            if [ "$HAVE_TLS" != 1 ]; then
                skip "$t (TLS development libraries not available)"
                continue
            fi
            ;;
    esac

    case "$server" in
        echo) start_echo_server ;;
        http) start_http_server ;;
        tls*) start_tls_server "${server#tls }" ;;
    esac
    set +e
    run_expected "$f" "$input" "$envkv" "$TMP/$t.exp.out" "$TMP/$t.exp.err"
    erc=$RUN_RC
    set -e
    stop_server

    case "$server" in
        echo) start_echo_server ;;
        http) start_http_server ;;
        tls*) start_tls_server "${server#tls }" ;;
    esac
    set +e
    run_native "$f" "$input" "$envkv" "$TMP/$t.nat.out" "$TMP/$t.nat.err"
    arc=$RUN_RC
    set -e
    stop_server

    if [ "$arc" -eq "$erc" ] && [ "$(cat "$TMP/$t.exp.out")" = "$(cat "$TMP/$t.nat.out")" ] \
       && ! grep -q "native backend declined" "$TMP/$t.nat.err"; then
        pass "native Windows parity: $t"
    else
        fail "native Windows parity: $t (rc=$arc expected_rc=$erc, got [$(cat "$TMP/$t.nat.out")], expected [$(cat "$TMP/$t.exp.out")], stderr [$(cat "$TMP/$t.nat.err")])"
    fi
done

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
