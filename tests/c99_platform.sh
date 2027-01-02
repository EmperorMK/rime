#!/usr/bin/env bash
# Proves Rime's portable C99 path and default backend selection on the host platform.
# Used by the CI matrix for Linux x86-64, Linux arm64, macOS and Windows (MSYS2).
# Usage: bash tests/c99_platform.sh [path-to-rime]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

RIME="${1:-${RIME:-./build/rime}}"
if [ ! -x "$RIME" ]; then
    echo "error: $RIME not found; build it first with 'make -j1'" >&2
    exit 1
fi

C99_CC="${CC:-}"
if [ -z "$C99_CC" ]; then
    if command -v gcc >/dev/null 2>&1; then
        C99_CC="gcc"
    else
        C99_CC="cc"
    fi
fi
if ! command -v "$C99_CC" >/dev/null 2>&1; then
    echo "error: C compiler '$C99_CC' not found" >&2
    exit 1
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/rime_c99_platform_XXXXXX")"
export RIME_CACHE_DIR="$TMP/cache"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0

pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

check_run() {
    local name="$1"
    local file="$2"
    local expected="$3"
    local got rc
    set +e
    got="$("$RIME" run "$file" --cc "$C99_CC" 2>&1)"
    rc=$?
    set -e
    if [ "$rc" -eq 0 ] && [ "$got" = "$expected" ]; then
        pass "rime run --cc $C99_CC: $name"
    else
        fail "rime run --cc $C99_CC: $name (rc=$rc, got [$got])"
    fi
}

check_run_default() {
    local name="$1"
    local file="$2"
    local expected="$3"
    shift 3
    local got rc
    set +e
    got="$("$RIME" run "$file" "$@" 2>&1)"
    rc=$?
    set -e
    if [ "$rc" -eq 0 ] && [ "$got" = "$expected" ]; then
        pass "rime run (default): $name"
    else
        fail "rime run (default): $name (rc=$rc, got [$got])"
    fi
}

check_run_scheduler() {
    local name="$1"
    local file="$2"
    local expected="$3"
    shift 3
    local got rc
    set +e
    got="$("$RIME" run "$file" "$@" 2>&1)"
    rc=$?
    set -e
    if [ "$rc" -eq 0 ] && [ "$got" = "$expected" ]; then
        pass "scheduler run: $name"
    else
        fail "scheduler run: $name (rc=$rc, got [$got])"
    fi
}

check_strict() {
    local name="$1"
    local file="$2"
    local expected="$3"
    local out="$TMP/strict_$name"
    if ! "$RIME" --emit-c "$file" \
        | "$C99_CC" -std=c99 -Wall -Wextra -pedantic -Werror -x c - -o "$out"; then
        fail "strict C99 compile ($C99_CC): $name"
        return
    fi
    pass "strict C99 compile ($C99_CC): $name"

    local bin="$out"
    if [ -f "${out}.exe" ]; then bin="${out}.exe"; fi
    local got rc
    set +e
    got="$("$bin" 2>&1)"
    rc=$?
    set -e
    if [ "$rc" -eq 0 ] && [ "$got" = "$expected" ]; then
        pass "strict C99 run ($C99_CC): $name"
    else
        fail "strict C99 run ($C99_CC): $name (rc=$rc, got [$got])"
    fi
}

echo "=== C99 platform proof: $(uname -s 2>/dev/null || echo unknown) $(uname -m 2>/dev/null || echo unknown) ==="

VERSION_OUT="$("$RIME" --version 2>&1)" && VERSION_RC=0 || VERSION_RC=$?
if [ "$VERSION_RC" -eq 0 ] && [[ "$VERSION_OUT" == "rime 0.1.0-stable"* ]] && [[ "$VERSION_OUT" == *"default-debug-backend:"* ]]; then
    pass "rime --version"
else
    fail "rime --version (rc=$VERSION_RC, got [$VERSION_OUT])"
fi

DOCTOR_OUT="$("$RIME" doctor 2>&1)" && DOCTOR_RC=0 || DOCTOR_RC=$?
if [ "$DOCTOR_RC" -eq 0 ] && [[ "$DOCTOR_OUT" == *"c compiler:"*"(ok)"* ]] && [[ "$DOCTOR_OUT" == *"cache limit:"* ]] && [[ "$DOCTOR_OUT" == *"registry:"* ]]; then
    pass "rime doctor"
else
    fail "rime doctor (rc=$DOCTOR_RC, got [$DOCTOR_OUT])"
fi

HELLO_EXPECTED="hello from rime"
VEC_EXPECTED=$'10\n30\nworld\n60'
MODULES_EXPECTED=$'10\n3\n9\n8\ntrue\nfalse\n10\n15\n1024'
JSON_EXPECTED=$'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\nfalse\nfalse\nfalse\nfalse\nfalse'
HTTP_EXPECTED=$'true\ntrue\ntrue\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue'
HTTP_PIPELINE_EXPECTED=$'true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n3\ntrue\n/one\n/two\n/three\ntrue\ntrue\ntrue\n2\nok\nok\ntrue\nfalse'
SCOPE_SPAWN_EXPECTED=$'45150\n33\n77\nfalse\ntrue'
CHANNEL_ATOMIC_EXPECTED=$'210\n4000'

# Default backend selection: native on supported hosts for Debug and Release, portable C99 elsewhere.
check_run_default "hello" tests/integration/hello.rime "$HELLO_EXPECTED"
check_run_default "http_parse" tests/integration/http_parse.rime "$HTTP_EXPECTED"
check_run_default "hello --release" tests/integration/hello.rime "$HELLO_EXPECTED" --release
check_run_default "hello --release --no-native" tests/integration/hello.rime "$HELLO_EXPECTED" --release --no-native

check_run "hello" tests/integration/hello.rime "$HELLO_EXPECTED"
check_run "vec_index" tests/integration/vec_index.rime "$VEC_EXPECTED"
check_run "modules_stdlib" tests/integration/modules_stdlib.rime "$MODULES_EXPECTED"
check_run "json_parse" tests/integration/json_parse.rime "$JSON_EXPECTED"
check_run "http_parse" tests/integration/http_parse.rime "$HTTP_EXPECTED"
check_run "http_pipeline" tests/integration/http_pipeline.rime "$HTTP_PIPELINE_EXPECTED"

check_strict "hello" tests/integration/hello.rime "$HELLO_EXPECTED"
check_strict "vec_index" tests/integration/vec_index.rime "$VEC_EXPECTED"
check_strict "modules_stdlib" tests/integration/modules_stdlib.rime "$MODULES_EXPECTED"
check_strict "http_pipeline" tests/integration/http_pipeline.rime "$HTTP_PIPELINE_EXPECTED"

# Scheduler modes use ucontext on POSIX and fibers on Windows.
check_run_scheduler "hello coop" tests/integration/hello.rime "$HELLO_EXPECTED" --scheduler=coop --scheduler-seed=1
check_run_scheduler "scope_spawn coop" tests/integration/scope_spawn.rime "$SCOPE_SPAWN_EXPECTED" --scheduler=coop --scheduler-seed=1
check_run_scheduler "channel_atomic workers" tests/integration/channel_atomic.rime "$CHANNEL_ATOMIC_EXPECTED" --scheduler=workers --workers=2

# Manifest path dependency on the host platform.
mkdir -p "$TMP/dep/src" "$TMP/app/src"
cat > "$TMP/dep/rime.toml" <<'EOF'
[package]
name = "helper"
version = "0.1.0"
entry = "src/main.rime"
EOF
cat > "$TMP/dep/src/main.rime" <<'EOF'
pub fn answer() -> i64 {
    return 42
}
EOF
cat > "$TMP/app/rime.toml" <<'EOF'
[package]
name = "app"
version = "0.1.0"
entry = "src/main.rime"

[dependencies]
helper = { path = "../dep" }
EOF
cat > "$TMP/app/src/main.rime" <<'EOF'
use helper.{answer}

pub fn main() -> i32 {
    println(answer())
    return 0
}
EOF
got="$("$RIME" run "$TMP/app" --release --cc "$C99_CC" 2>&1)" && rc=0 || rc=$?
if [ "$rc" -eq 0 ] && [ "$got" = "42" ]; then
    pass "manifest path dependency run ($C99_CC)"
else
    fail "manifest path dependency run ($C99_CC) (rc=$rc, got [$got])"
fi

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
