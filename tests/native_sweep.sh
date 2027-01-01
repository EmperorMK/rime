#!/usr/bin/env bash
# Sweep tests/integration for native-backend declines and C99 output parity.
# Each program (a file with `pub fn main`) is built natively with --stats
# (cache-bypassed) and run under both the native and C99 backends; stdout and
# exit codes must match. Helper modules without an entry point are skipped.
set -u

cd "$(dirname "$0")/.." || exit 1

if [ ! -x build/rime ]; then
    echo "missing build/rime; run make -j2 first" >&2
    exit 1
fi

tmp=$(mktemp -d /tmp/rime_native_sweep.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
cache="$tmp/cache"
mkdir -p "$cache"

declare -i total=0 declines=0 mismatches=0
for f in tests/integration/*.rime; do
    if ! grep -qE '^[[:space:]]*(pub[[:space:]]+)?(async[[:space:]]+)?fn[[:space:]]+main[[:space:]]*\(' "$f"; then
        echo "SKIP $f (helper module: no pub fn main)"
        continue
    fi
    total+=1
    base=$(basename "$f" .rime)

    RIME_CACHE_DIR="$cache" ./build/rime build "$f" --native --dev --stats \
        -o "$tmp/$base.bin" >"$tmp/$base.build.out" 2>"$tmp/$base.build.err"
    rc=$?
    if [ "$rc" -ne 0 ] || grep -q "native backend declined" "$tmp/$base.build.out" "$tmp/$base.build.err"; then
        echo "DECLINE $f (rc=$rc)"
        cat "$tmp/$base.build.err"
        declines+=1
        continue
    fi

    RIME_CACHE_DIR="$cache" timeout 60 ./build/rime run "$f" --native \
        >"$tmp/$base.native.out" 2>"$tmp/$base.native.err"
    native_rc=$?
    RIME_CACHE_DIR="$cache" timeout 60 ./build/rime run "$f" --no-native \
        >"$tmp/$base.c99.out" 2>"$tmp/$base.c99.err"
    c99_rc=$?

    if [ "$native_rc" -ne "$c99_rc" ] || ! cmp -s "$tmp/$base.native.out" "$tmp/$base.c99.out"; then
        echo "MISMATCH $f (native_rc=$native_rc c99_rc=$c99_rc)"
        mismatches+=1
    else
        echo "OK $f (rc=$native_rc)"
    fi
done

echo "total: $total declines: $declines parity mismatches: $mismatches"
if [ "$declines" -eq 0 ] && [ "$mismatches" -eq 0 ]; then
    exit 0
fi
exit 1
