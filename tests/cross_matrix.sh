#!/usr/bin/env bash
# Host compiler portability and cross-compilation matrix for Rime.
# Usage: bash tests/cross_matrix.sh [path-to-rime]
# Detects the installed compilers and skips absent ones with a clear message.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

RIME="${1:-${RIME:-./build/rime}}"
if [ ! -x "$RIME" ]; then
    echo "error: $RIME not found; build it first with 'make -j1'" >&2
    exit 1
fi

TMP="$(mktemp -d /tmp/rime_cross_matrix_XXXXXX)"
export RIME_CACHE_DIR="$TMP/cache"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0

pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
skip() { echo "  SKIP: $1"; }

expected_output() {
    case "$1" in
        hello)           printf 'hello from rime' ;;
        vec_index)       printf '10\n30\nworld\n60' ;;
        for_loop)        printf '60\n10\n3600\n10\n0\n3\n9\n8\n3\n0\n63\n6\n14\n13\n3\n4\n22' ;;
        map_keys)        printf '3\n6\n60\n3\n2\n0\n9\n2' ;;
        extern_c)        printf '7\n4\n5' ;;
        extern_cstr)     printf '4\n5' ;;
        extern_callback) printf 'hi\nbye' ;;
        extern_struct)   printf '2\n1\n3\n5\n2\ntrue\ntrue' ;;
        modules_stdlib) printf '10\n3\n9\n8\ntrue\nfalse\n10\n15\n1024' ;;
        *) return 1 ;;
    esac
}

RUNTIME_TESTS=(hello vec_index for_loop map_keys extern_c extern_cstr extern_callback extern_struct)
STRICT_TESTS=(hello vec_index for_loop modules_stdlib)

have_aarch64_runner() {
    command -v qemu-aarch64 >/dev/null 2>&1 && [ -d /usr/aarch64-linux-gnu ]
}

check_rime_run() {
    local compiler="$1" test_name="$2"
    local expected got
    expected="$(expected_output "$test_name")"
    if got="$("$RIME" run "tests/integration/$test_name.rime" --cc "$compiler" 2>&1)" \
       && [ "$got" = "$expected" ]; then
        pass "rime run --cc $compiler: $test_name"
    else
        fail "rime run --cc $compiler: $test_name (got [$got])"
    fi
}

check_cc_env() {
    local compiler="$1" test_name="$2"
    local expected got
    expected="$(expected_output "$test_name")"
    if got="$(CC="$compiler" "$RIME" run "tests/integration/$test_name.rime" 2>&1)" \
       && [ "$got" = "$expected" ]; then
        pass "CC=$compiler rime run: $test_name"
    else
        fail "CC=$compiler rime run: $test_name (got [$got])"
    fi
}

check_strict_c() {
    local mode="$1" compiler="$2" test_name="$3"
    local tag="${compiler##*/}"
    local out="$TMP/${mode}_${tag}_${test_name}"
    local expected got
    if ! "$RIME" --emit-c "tests/integration/$test_name.rime" \
        | "$compiler" -std=c99 -Wall -Wextra -pedantic -Werror -x c - -o "$out"; then
        fail "$mode strict C ($compiler): $test_name"
        return
    fi
    pass "$mode strict C ($compiler): $test_name"

    expected="$(expected_output "$test_name")"
    if [ "$mode" = "cross" ]; then
        if have_aarch64_runner; then
            if got="$(qemu-aarch64 -L /usr/aarch64-linux-gnu "$out" 2>&1)" \
               && [ "$got" = "$expected" ]; then
                pass "qemu-aarch64 run of emit-c ($compiler): $test_name"
            else
                fail "qemu-aarch64 run of emit-c ($compiler): $test_name (got [$got])"
            fi
        else
            skip "qemu-aarch64 run of emit-c ($compiler): $test_name (qemu-aarch64 or /usr/aarch64-linux-gnu not installed)"
        fi
    else
        if got="$("$out" 2>&1)" && [ "$got" = "$expected" ]; then
            pass "strict C run ($compiler): $test_name"
        else
            fail "strict C run ($compiler): $test_name (got [$got])"
        fi
    fi
}

check_cross_build() {
    local compiler="$1" test_name="$2"
    local out="$TMP/${test_name}_aarch64"
    local expected got
    if "$RIME" build "tests/integration/$test_name.rime" --cc "$compiler" -o "$out"; then
        pass "cross build --cc $compiler: $test_name"
    else
        fail "cross build --cc $compiler: $test_name"
        return
    fi
    if have_aarch64_runner; then
        expected="$(expected_output "$test_name")"
        if got="$(qemu-aarch64 -L /usr/aarch64-linux-gnu "$out" 2>&1)" \
           && [ "$got" = "$expected" ]; then
            pass "qemu-aarch64 run of build ($compiler): $test_name"
        else
            fail "qemu-aarch64 run of build ($compiler): $test_name (got [$got])"
        fi
    else
        skip "qemu-aarch64 run of build ($compiler): $test_name (qemu-aarch64 or /usr/aarch64-linux-gnu not installed)"
    fi
}

echo "=== Host compiler matrix ==="
HOST_COMPILERS=()
if command -v gcc >/dev/null 2>&1; then
    HOST_COMPILERS+=(gcc)
elif command -v cc >/dev/null 2>&1; then
    HOST_COMPILERS+=(cc)
fi
if command -v clang >/dev/null 2>&1; then
    HOST_COMPILERS+=(clang)
fi

if [ "${#HOST_COMPILERS[@]}" -eq 0 ]; then
    skip "host C compiler (gcc/cc/clang) not installed"
else
    for compiler in "${HOST_COMPILERS[@]}"; do
        for t in "${RUNTIME_TESTS[@]}"; do
            check_rime_run "$compiler" "$t"
        done
        for t in "${STRICT_TESTS[@]}"; do
            check_strict_c host "$compiler" "$t"
        done
        check_cc_env "$compiler" hello
    done
fi

echo "=== Cross-compiler matrix ==="
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    for t in "${STRICT_TESTS[@]}"; do
        check_cross_build aarch64-linux-gnu-gcc "$t"
        check_strict_c cross aarch64-linux-gnu-gcc "$t"
    done
    expected="$(expected_output hello)"
    if CC=aarch64-linux-gnu-gcc "$RIME" build tests/integration/hello.rime -o "$TMP/hello_cc_env_arm64"; then
        pass "CC=aarch64-linux-gnu-gcc rime build: hello"
    else
        fail "CC=aarch64-linux-gnu-gcc rime build: hello"
    fi
    if have_aarch64_runner; then
        if got="$(qemu-aarch64 -L /usr/aarch64-linux-gnu "$TMP/hello_cc_env_arm64" 2>&1)" \
           && [ "$got" = "$expected" ]; then
            pass "qemu-aarch64 run of CC=aarch64-linux-gnu-gcc build: hello"
        else
            fail "qemu-aarch64 run of CC=aarch64-linux-gnu-gcc build: hello (got [$got])"
        fi
    else
        skip "qemu-aarch64 run of CC=aarch64-linux-gnu-gcc build: hello (qemu-aarch64 or /usr/aarch64-linux-gnu not installed)"
    fi
else
    skip "aarch64-linux-gnu-gcc not installed"
fi

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
