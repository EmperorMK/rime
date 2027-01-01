#!/usr/bin/env bash
# Cross-checks macOS Mach-O assembly emission and object assembly with clang.
# Runs on Linux/macOS without an Apple SDK; it only assembles, it does not link.
# Usage: bash tests/macho_cross.sh [path-to-rime]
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

TMP="$(mktemp -d "${TMPDIR:-/tmp}/rime_macho_cross_XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

if ! printf 'int main(void){return 0;}\n' \
   | clang --target=x86_64-apple-macos11 -x c - -c -o "$TMP/probe.o" >/dev/null 2>&1; then
    echo "SKIP: clang cannot assemble Mach-O objects"
    exit 0
fi

PASS=0
FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

check_macho() {
    local obj="$1" expect_main="$2" expect_stdout="$3"
    python3 - "$obj" "$expect_main" "$expect_stdout" <<'PY'
import struct, sys
path, expect_main, expect_stdout = sys.argv[1:4]
data = open(path, 'rb').read()
magic = data[:4]
if magic != b'\xcf\xfa\xed\xfe':
    print(f"bad Mach-O magic {magic.hex()}")
    sys.exit(1)
_, _, _, _, ncmds, _, _, _ = struct.unpack_from('<IIIIIIII', data, 0)
off = 32
symtab = None
for _ in range(ncmds):
    cmd, cmdsize = struct.unpack_from('<II', data, off)
    if cmd == 0x2:
        symoff, nsyms, stroff, strsize = struct.unpack_from('<IIII', data, off + 8)
        symtab = (symoff, nsyms, stroff, strsize)
        break
    off += cmdsize
if symtab is None:
    print("missing LC_SYMTAB")
    sys.exit(1)
symoff, nsyms, stroff, _ = symtab
undefined = set()
defined = set()
for i in range(nsyms):
    strx, ntype, nsect, _, _ = struct.unpack_from('<IBBhQ', data, symoff + i * 16)
    end = data.find(b'\0', stroff + strx)
    name = data[stroff + strx:end].decode('utf-8', 'replace')
    if (ntype & 0x0e) == 0:
        undefined.add(name)
    else:
        defined.add(name)
bad = sorted(n for n in undefined if not n.startswith('_') or n.startswith('_.'))
if bad:
    print(f"bad undefined symbols: {bad}")
    sys.exit(1)
if expect_main not in defined:
    print(f"missing defined symbol {expect_main}")
    sys.exit(1)
if expect_stdout not in undefined:
    print(f"missing undefined symbol {expect_stdout}")
    sys.exit(1)
if '_fwrite' not in undefined and '_fprintf' not in undefined:
    print("missing libc symbol reference")
    sys.exit(1)
PY
}

CASES=()
for f in tests/integration/*.rime; do
    if grep -qE '^[[:space:]]*(pub[[:space:]]+)?(async[[:space:]]+)?fn[[:space:]]+main[[:space:]]*\(' "$f"; then
        CASES+=("$(basename "$f" .rime)")
    fi
done

for arch in x86_64 aarch64; do
    target="x86_64-apple-macos11"
    [ "$arch" = "aarch64" ] && target="arm64-apple-macos11"
    cat > "$TMP/$arch-debug.rime" <<'EOF'
pub fn main() -> i32 {
    let debug_value: i64 = 7
    println(debug_value)
    return 0
}
EOF
    if "$RIME" --emit-asm "$TMP/$arch-debug.rime" --arch "$arch" --os macos --debug-info > "$TMP/$arch-debug.s" 2>/dev/null \
       && grep -q '__DWARF,__debug_info' "$TMP/$arch-debug.s" \
       && grep -q '__DWARF,__debug_abbrev' "$TMP/$arch-debug.s" \
       && clang --target="$target" -c "$TMP/$arch-debug.s" -o "$TMP/$arch-debug.o" 2>/dev/null \
       && grep -a -q '__debug_info' "$TMP/$arch-debug.o" \
       && grep -a -q '__debug_abbrev' "$TMP/$arch-debug.o" \
       && grep -a -q 'debug_value' "$TMP/$arch-debug.o"; then
        pass "$arch Mach-O --debug-info emits variable/type DWARF"
    else
        fail "$arch Mach-O --debug-info emits variable/type DWARF"
    fi
    failures=0
    for t in "${CASES[@]}"; do
        asm="$TMP/$arch-$t.s"
        obj="$TMP/$arch-$t.o"
        if ! "$RIME" --emit-asm "tests/integration/$t.rime" --arch "$arch" \
               --os macos >"$asm" 2>"$TMP/$arch-$t.emit.err"; then
            fail "$arch emit $t: $(head -1 "$TMP/$arch-$t.emit.err")"
            failures=$((failures + 1))
            continue
        fi
        if grep -qE 'GNU-stack|@PLT|:got:|:lo12:' "$asm"; then
            fail "$arch emit $t: Linux-only assembly syntax leaked"
            failures=$((failures + 1))
            continue
        fi
        if ! clang --target="$target" -c "$asm" -o "$obj" \
             2>"$TMP/$arch-$t.clang.err"; then
            fail "$arch clang assemble $t: $(head -2 "$TMP/$arch-$t.clang.err" | tr '\n' ' ')"
            failures=$((failures + 1))
            continue
        fi
        if [ "$t" = "hello" ]; then
            if ! check_macho "$obj" "_main" "___stdoutp" >"$TMP/$arch.hello.sym.err"; then
                fail "$arch Mach-O symbol check: $(cat "$TMP/$arch.hello.sym.err")"
                failures=$((failures + 1))
            fi
        fi
    done
    if [ "$failures" -eq 0 ]; then
        pass "all ${#CASES[@]} integration programs emit and assemble as $arch Mach-O"
    fi
done

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
