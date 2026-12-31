#!/usr/bin/env bash
# Verifies that --reproducible produces byte-identical native and C99 binaries
# across different source and output paths.
set -euo pipefail

RIME="${1:-./build/rime}"
if [ ! -x "$RIME" ]; then
    echo "usage: $0 [path-to-rime]" >&2
    exit 2
fi

TMP_ROOT="$(mktemp -d /tmp/rime_repro_XXXXXX)"
trap 'rm -rf "$TMP_ROOT"' EXIT

mkdir -p "$TMP_ROOT/a" "$TMP_ROOT/b" "$TMP_ROOT/cache_a" "$TMP_ROOT/cache_b"
cat > "$TMP_ROOT/a/main.rime" <<'EOF'
pub fn main() -> i32 {
    println("reproducible")
    return 0
}
EOF
cp "$TMP_ROOT/a/main.rime" "$TMP_ROOT/b/main.rime"

run_build() {
    local src="$1" out="$2" cache="$3"
    shift 3
    RIME_CACHE_DIR="$cache" "$RIME" build "$src" --release --reproducible "$@" -o "$out" >/dev/null
}

checks=0
failures=0
check() {
    local name="$1"
    shift
    if "$@"; then
        echo "  PASS: $name"
        checks=$((checks + 1))
    else
        echo "  FAIL: $name"
        failures=$((failures + 1))
    fi
}

run_build "$TMP_ROOT/a/main.rime" "$TMP_ROOT/a/native_a" "$TMP_ROOT/cache_a" --native
run_build "$TMP_ROOT/b/main.rime" "$TMP_ROOT/b/native_b" "$TMP_ROOT/cache_b" --native
run_build "$TMP_ROOT/a/main.rime" "$TMP_ROOT/a/c99_a" "$TMP_ROOT/cache_a"
run_build "$TMP_ROOT/b/main.rime" "$TMP_ROOT/b/c99_b" "$TMP_ROOT/cache_b"

check "native binary output" test "$("$TMP_ROOT/a/native_a")" = "reproducible"
check "C99 binary output" test "$("$TMP_ROOT/a/c99_a")" = "reproducible"
check "native binary is byte-identical across paths" cmp -s "$TMP_ROOT/a/native_a" "$TMP_ROOT/b/native_b"
check "C99 binary is byte-identical across paths" cmp -s "$TMP_ROOT/a/c99_a" "$TMP_ROOT/b/c99_b"

echo "=== Summary: $checks passed, $failures failed ==="
exit "$failures"
