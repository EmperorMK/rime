#!/usr/bin/env bash
# Cross-checks Windows COFF assembly emission and object assembly with clang.
# Runs on Linux/macOS without Windows headers; it only assembles, it does not link.
# Usage: bash tests/windows_cross.sh [path-to-rime]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

RIME="${1:-${RIME:-./build/rime}}"
if [ ! -x "$RIME" ]; then
    echo "error: $RIME not found; build it first with 'make -j1'" >&2
    exit 1
fi
if ! command -v clang >/dev/null 2>&1; then
    echo "SKIP: clang not installed"
    exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/rime_windows_cross_XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

if ! printf 'int main(void){return 0;}\n' \
   | clang --target=x86_64-pc-windows-gnu -x c - -c -o "$TMP/probe.o" >/dev/null 2>&1; then
    echo "SKIP: clang cannot assemble COFF objects"
    exit 0
fi

PASS=0
FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

check_coff() {
    local obj="$1"
    python3 - "$obj" <<'PY'
import struct, sys
path = sys.argv[1]
data = open(path, 'rb').read()
machine = struct.unpack_from('<H', data, 0)[0]
if machine != 0x8664:
    print(f"bad COFF machine 0x{machine:x}")
    sys.exit(1)
symoff, nsyms = struct.unpack_from('<II', data, 8)
stroff = symoff + nsyms * 18
undefined = set()
defined = set()
for i in range(nsyms):
    off = symoff + i * 18
    raw_name = data[off:off + 8]
    if raw_name[:4] == b'\0\0\0\0':
        strx = struct.unpack_from('<I', raw_name, 4)[0]
        end = data.find(b'\0', stroff + strx)
        name = data[stroff + strx:end].decode('utf-8', 'replace')
    else:
        name = raw_name.rstrip(b'\0').decode('utf-8', 'replace')
    secnum = struct.unpack_from('<h', data, off + 12)[0]
    if secnum == 0:
        undefined.add(name)
    else:
        defined.add(name)
if 'main' not in defined:
    print('missing defined symbol main')
    sys.exit(1)
if '__getreent' not in undefined:
    print('missing undefined symbol __getreent')
    sys.exit(1)
if 'fwrite' not in undefined and 'fprintf' not in undefined:
    print('missing libc symbol reference')
    sys.exit(1)
for name in undefined:
    if name.startswith('_') and not name.startswith('__imp_') and name != '__getreent':
        print(f'non-Windows symbol name: {name}')
        sys.exit(1)
PY
}

CASES=()
for f in tests/integration/*.rime; do
    if grep -qE '^[[:space:]]*(pub[[:space:]]+)?fn[[:space:]]+main[[:space:]]*\(' "$f"; then
        CASES+=("$(basename "$f" .rime)")
    fi
done

cat > "$TMP/debug.rime" <<'EOF'
pub fn main() -> i32 {
    let debug_value: i64 = 7
    println(debug_value)
    return 0
}
EOF
if "$RIME" --emit-asm "$TMP/debug.rime" --arch x86_64 --os windows --debug-info > "$TMP/debug.s" 2>/dev/null \
   && grep -q '\.section \.debug_info,"dr"' "$TMP/debug.s" \
   && clang --target=x86_64-pc-windows-gnu -c "$TMP/debug.s" -o "$TMP/debug.o" 2>/dev/null \
   && grep -a -q 'debug_info' "$TMP/debug.o" \
   && grep -a -q 'debug_abbrev' "$TMP/debug.o" \
   && grep -a -q 'debug_value' "$TMP/debug.o"; then
    pass "x86_64 COFF --debug-info emits variable/type DWARF"
else
    fail "x86_64 COFF --debug-info emits variable/type DWARF"
fi

failures=0
for t in "${CASES[@]}"; do
    asm="$TMP/$t.s"
    obj="$TMP/$t.o"
    if ! "$RIME" --emit-asm "tests/integration/$t.rime" --arch x86_64 \
           --os windows >"$asm" 2>"$TMP/$t.emit.err"; then
        fail "windows-x86_64 emit $t: $(head -1 "$TMP/$t.emit.err")"
        failures=$((failures + 1))
        continue
    fi
    if grep -qE 'GNU-stack|@PLT|@GOTPCREL|\.type |\.size ' "$asm"; then
        fail "windows-x86_64 emit $t: Linux-only assembly syntax leaked"
        failures=$((failures + 1))
        continue
    fi
    if ! clang --target=x86_64-pc-windows-gnu -c "$asm" -o "$obj" \
         2>"$TMP/$t.clang.err"; then
        fail "windows-x86_64 clang assemble $t: $(head -2 "$TMP/$t.clang.err" | tr '\n' ' ')"
        failures=$((failures + 1))
        continue
    fi
    if [ "$t" = "hello" ]; then
        if ! check_coff "$obj" >"$TMP/hello.sym.err"; then
            fail "windows-x86_64 COFF symbol check: $(cat "$TMP/hello.sym.err")"
            failures=$((failures + 1))
        fi
    fi
done
if [ "$failures" -eq 0 ]; then
    pass "all ${#CASES[@]} integration programs emit and assemble as x86_64 COFF"
fi

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
