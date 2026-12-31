#!/usr/bin/env bash
# Exercises the native AArch64 backend. On a Linux aarch64 host this runs
# `rime run --native`; on Linux x86-64 with an AArch64 cross compiler and
# qemu-aarch64 it cross-builds with `--native --arch aarch64` and runs the
# resulting binary under emulation.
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
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0

pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

CASES=(hello arith_control extern_c comptime const_chain mir_opt \
       mod_priv_const mod_priv_scope pkg_vis_use)

if [ "$(uname -s 2>/dev/null || echo unknown)" != "Linux" ]; then
    echo "SKIP: the native AArch64 backend requires Linux (host $(uname -s 2>/dev/null || echo unknown))"
    exit 0
fi

# An explicit unsupported construct must decline with an AArch64 diagnostic.
if ! "$RIME" --emit-asm tests/integration/adts_match.rime --arch aarch64 \
       >/dev/null 2>"$TMP/decline.err" \
   && grep -q "aarch64 native backend:" "$TMP/decline.err"; then
    pass "unsupported construct declines with an AArch64 diagnostic"
else
    fail "unsupported construct declines with an AArch64 diagnostic: $(cat "$TMP/decline.err")"
fi

HOST_ARCH="$(uname -m)"
if [ "$HOST_ARCH" = "aarch64" ] || [ "$HOST_ARCH" = "arm64" ]; then
    for t in "${CASES[@]}"; do
        f="tests/integration/$t.rime"
        set +e
        expected="$("$RIME" run "$f" --no-native 2>"$TMP/$t.c99.err")"
        erc=$?
        actual="$("$RIME" run "$f" --native 2>"$TMP/$t.native.err")"
        arc=$?
        set -e
        if [ "$arc" -eq 0 ] && [ "$erc" -eq 0 ] \
           && [ "$actual" = "$expected" ] \
           && ! grep -q "native backend declined" "$TMP/$t.native.err"; then
            pass "native aarch64 host: $t"
        else
            fail "native aarch64 host: $t (rc=$arc, got [$actual], expected [$expected], stderr [$(cat "$TMP/$t.native.err")])"
        fi
    done
    echo "=== Summary: $PASS passed, $FAIL failed ==="
    [ "$FAIL" -eq 0 ]
    exit 0
fi

if ! command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 \
   || ! command -v qemu-aarch64 >/dev/null 2>&1 \
   || [ ! -d /usr/aarch64-linux-gnu ]; then
    echo "SKIP: aarch64-linux-gnu-gcc, qemu-aarch64, or /usr/aarch64-linux-gnu not installed (host $HOST_ARCH)"
    echo "=== Summary: $PASS passed, $FAIL failed ==="
    [ "$FAIL" -eq 0 ]
    exit 0
fi

for t in "${CASES[@]}"; do
    f="tests/integration/$t.rime"
    set +e
    expected="$("$RIME" run "$f" --no-native 2>"$TMP/$t.c99.err")"
    erc=$?
    "$RIME" build "$f" --native --arch aarch64 --cc aarch64-linux-gnu-gcc \
        -o "$TMP/$t" 2>"$TMP/$t.build.err"
    brc=$?
    set -e
    if [ "$brc" -ne 0 ] || grep -q "native backend declined" "$TMP/$t.build.err"; then
        fail "cross-built native aarch64: $t (build rc=$brc, stderr [$(cat "$TMP/$t.build.err")])"
        continue
    fi
    set +e
    actual="$(qemu-aarch64 -L /usr/aarch64-linux-gnu "$TMP/$t")"
    arc=$?
    set -e
    if [ "$arc" -eq 0 ] && [ "$arc" = "$erc" ] && [ "$actual" = "$expected" ]; then
        pass "cross-built native aarch64: $t"
    else
        fail "cross-built native aarch64: $t (rc=$arc, got [$actual], expected [$expected])"
    fi
done

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
