#!/usr/bin/env bash
# Exercises the native AArch64 backend across every runnable integration
# program. On a Linux aarch64 host this runs `rime run --native`; on Linux
# x86-64 with an AArch64 cross compiler and qemu-aarch64 it cross-builds with
# `--native --arch aarch64` and runs the resulting binary under emulation.
# Usage: bash tests/aarch64_native.sh [path-to-rime]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

RIME="${1:-${RIME:-./build/rime}}"
if [ ! -x "$RIME" ]; then
    echo "error: $RIME not found; build it first with 'make -j1'" >&2
    exit 1
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/rime_a64_native_XXXXXX")"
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

if [ "$(uname -s 2>/dev/null || echo unknown)" != "Linux" ]; then
    echo "SKIP: the native AArch64 backend requires Linux (host $(uname -s 2>/dev/null || echo unknown))"
    exit 0
fi

HOST_ARCH="$(uname -m)"
if [ "$HOST_ARCH" = "aarch64" ] || [ "$HOST_ARCH" = "arm64" ]; then
    MODE=host
else
    if ! command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 \
       || ! command -v qemu-aarch64 >/dev/null 2>&1 \
       || [ ! -d /usr/aarch64-linux-gnu ]; then
        echo "SKIP: aarch64-linux-gnu-gcc, qemu-aarch64, or /usr/aarch64-linux-gnu not installed (host $HOST_ARCH)"
        echo "=== Summary: $PASS passed, $FAIL failed ==="
        [ "$FAIL" -eq 0 ]
        exit 0
    fi
    MODE=cross
fi

# Check whether the TLS test cases can link on this host/toolchain.
HAVE_TLS=0
TLS_CC=gcc
[ "$MODE" = "cross" ] && TLS_CC=aarch64-linux-gnu-gcc
if command -v "$TLS_CC" >/dev/null 2>&1 && command -v openssl >/dev/null 2>&1 \
   && printf 'int main(void){return 0;}\n' \
      | "$TLS_CC" -x c - -lssl -lcrypto -o "$TMP/tlscheck" >/dev/null 2>&1; then
    HAVE_TLS=1
    openssl req -x509 -newkey rsa:2048 -nodes -keyout "$TMP/k.pem" \
        -out "$TMP/c.pem" -days 1 -subj /CN=localhost >/dev/null 2>&1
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
    local ready=0
    for _ in $(seq 1 50); do
        if (exec 3<>/dev/tcp/127.0.0.1/"$port") 2>/dev/null; then
            ready=1
            break
        fi
        sleep 0.1
    done
    if [ "$ready" != 1 ]; then
        return 1
    fi
}

# String ordering is supported by the AArch64 backend.
if "$RIME" --emit-asm tests/integration/str_methods.rime --arch aarch64 \
       >"$TMP/str_ordering.s" 2>"$TMP/decline.err" \
   && grep -q "bl .Lrime_str_cmp" "$TMP/str_ordering.s"; then
    pass "string ordering emits with an AArch64 backend implementation"
else
    fail "string ordering emits with an AArch64 backend implementation: $(cat "$TMP/decline.err")"
fi

CASES=()
for f in tests/integration/*.rime; do
    if grep -qE '^[[:space:]]*(pub[[:space:]]+)?(async[[:space:]]+)?fn[[:space:]]+main[[:space:]]*\(' "$f"; then
        CASES+=("$(basename "$f" .rime)")
    fi
done

# Every runnable program must at least emit AArch64 assembly (no declines).
CODEGEN_FAIL=0
for t in "${CASES[@]}"; do
    if ! "$RIME" --emit-asm "tests/integration/$t.rime" --arch aarch64 \
           >/dev/null 2>"$TMP/codegen_$t.err"; then
        fail "codegen aarch64: $t ($(tail -1 "$TMP/codegen_$t.err"))"
        CODEGEN_FAIL=$((CODEGEN_FAIL + 1))
    fi
done
if [ "$CODEGEN_FAIL" -eq 0 ]; then
    pass "all ${#CASES[@]} runnable integration programs emit AArch64 assembly"
fi

# External call stack arguments (more than eight GP registers).
if [ "$MODE" = "host" ]; then
    set +e
    MANY_OUT="$(timeout 30 "$RIME" run tests/aarch64/excess_args.rime --native 2>"$TMP/many.err")"
    MANY_RC=$?
    set -e
else
    set +e
    "$RIME" build tests/aarch64/excess_args.rime --native --arch aarch64 \
        --cc aarch64-linux-gnu-gcc -o "$TMP/excess_args" 2>"$TMP/many.err"
    MANY_BUILD_RC=$?
    set -e
    if [ "$MANY_BUILD_RC" -eq 0 ]; then
        set +e
        MANY_OUT="$(timeout 30 qemu-aarch64 -L /usr/aarch64-linux-gnu \
            "$TMP/excess_args" 2>>"$TMP/many.err")"
        MANY_RC=$?
        set -e
    else
        MANY_OUT=""
        MANY_RC=1
    fi
fi
if [ "$MANY_RC" -eq 0 ] && [ "$MANY_OUT" = "stack-args:1" ]; then
    pass "extern C stack arguments on AArch64"
else
    fail "extern C stack arguments on AArch64 (rc=$MANY_RC, got [$MANY_OUT], stderr [$(cat "$TMP/many.err")])"
fi

run_expected() {
    local f="$1" input="$2" envkv="$3" out="$4" err="$5"
    set +e
    if [ -n "$envkv" ]; then
        printf "%b" "$input" | env "$envkv" timeout 30 "$RIME" run "$f" --no-native >"$out" 2>"$err"
    else
        printf "%b" "$input" | timeout 30 "$RIME" run "$f" --no-native >"$out" 2>"$err"
    fi
    local rc=$?
    set -e
    return "$rc"
}

run_native() {
    local f="$1" bin="$2" input="$3" envkv="$4" out="$5" err="$6"
    set +e
    if [ "$MODE" = "host" ]; then
        if [ -n "$envkv" ]; then
            printf "%b" "$input" | env "$envkv" timeout 30 "$RIME" run "$f" --native >"$out" 2>"$err"
        else
            printf "%b" "$input" | timeout 30 "$RIME" run "$f" --native >"$out" 2>"$err"
        fi
    else
        if [ -n "$envkv" ]; then
            printf "%b" "$input" | env "$envkv" timeout 30 \
                qemu-aarch64 -L /usr/aarch64-linux-gnu "$bin" >"$out" 2>"$err"
        else
            printf "%b" "$input" | timeout 30 \
                qemu-aarch64 -L /usr/aarch64-linux-gnu "$bin" >"$out" 2>"$err"
        fi
    fi
    local rc=$?
    set -e
    return "$rc"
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
        tcp_echo)    server=echo ;;
        http_get)    server=http ;;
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
    if [[ "$t" == tls_self || "$t" == https_self || "$t" == tls_server ]] && [ "$HAVE_TLS" != 1 ]; then
        continue
    fi

    bin="$TMP/$t"
    if [ "$MODE" = "cross" ]; then
        set +e
        "$RIME" build "$f" --native --arch aarch64 --cc aarch64-linux-gnu-gcc \
            -o "$bin" 2>"$TMP/$t.build.err"
        brc=$?
        set -e
        if [ "$brc" -ne 0 ] || grep -q "native backend declined" "$TMP/$t.build.err"; then
            fail "cross-built native aarch64: $t (build rc=$brc, stderr [$(cat "$TMP/$t.build.err")])"
            continue
        fi
    fi

    case "$server" in
        echo) start_echo_server ;;
        http) start_http_server ;;
        tls*) start_tls_server "${server#tls }" || true ;;
    esac
    run_expected "$f" "$input" "$envkv" "$TMP/$t.exp.out" "$TMP/$t.exp.err"
    erc=$?
    stop_server

    case "$server" in
        echo) start_echo_server ;;
        http) start_http_server ;;
        tls*) start_tls_server "${server#tls }" || true ;;
    esac
    run_native "$f" "$bin" "$input" "$envkv" "$TMP/$t.nat.out" "$TMP/$t.nat.err"
    arc=$?
    stop_server

    if [ "$arc" -eq "$erc" ] && cmp -s "$TMP/$t.exp.out" "$TMP/$t.nat.out" \
       && ! grep -q "native backend declined" "$TMP/$t.nat.err"; then
        pass "native aarch64 parity: $t"
    else
        fail "native aarch64 parity: $t (rc=$arc expected_rc=$erc, got [$(cat "$TMP/$t.nat.out")], expected [$(cat "$TMP/$t.exp.out")], stderr [$(cat "$TMP/$t.nat.err")])"
    fi
done

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
