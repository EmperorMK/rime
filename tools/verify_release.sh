#!/usr/bin/env bash
# Verifies a downloaded Rime release directory:
#   1. SHA256SUMS and per-artifact .sha256 files
#   2. optional GPG signature (SHA256SUMS.asc)
#   3. optional GitHub build provenance attestations (when gh is available)
set -euo pipefail

DIR="."
REPO="EmperorMK/rime"
SKIP_ATTEST=0
SKIP_GPG=0

while [ $# -gt 0 ]; do
    case "$1" in
        --repo)
            REPO="$2"
            shift 2
            ;;
        --skip-attestation)
            SKIP_ATTEST=1
            shift
            ;;
        --skip-gpg)
            SKIP_GPG=1
            shift
            ;;
        -h|--help)
            echo "usage: $0 [release-dir] [--repo owner/name] [--skip-attestation] [--skip-gpg]"
            exit 0
            ;;
        *)
            DIR="$1"
            shift
            ;;
    esac
done

if [ ! -d "$DIR" ]; then
    echo "error: release directory '$DIR' does not exist" >&2
    exit 2
fi
cd "$DIR"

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

sha256_check() {
    local file="$1"
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum -c "$file"
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 -c "$file"
    else
        echo "error: neither sha256sum nor shasum is installed" >&2
        return 2
    fi
}

if [ -f SHA256SUMS ]; then
    check "SHA256SUMS checksums" sha256_check SHA256SUMS
else
    check "SHA256SUMS exists" false
fi

shopt -s nullglob
per_file=(*.sha256)
shopt -u nullglob
for f in "${per_file[@]}"; do
    check "per-artifact checksum $f" sha256_check "$f"
done

if [ "$SKIP_GPG" -eq 0 ]; then
    if [ -f SHA256SUMS.asc ]; then
        if command -v gpg >/dev/null 2>&1; then
            check "GPG signature SHA256SUMS.asc" gpg --batch --verify SHA256SUMS.asc SHA256SUMS
        else
            check "GPG signature SHA256SUMS.asc (gpg installed)" false
        fi
    else
        echo "  SKIP: SHA256SUMS.asc not present"
    fi
fi

if [ "$SKIP_ATTEST" -eq 0 ]; then
    if command -v gh >/dev/null 2>&1; then
        subjects=()
        for f in rime-linux-x86-64 rime-linux-arm64 rime-macos-arm64 rime-macos-x86-64 rime-windows-x86-64.exe SHA256SUMS; do
            [ -f "$f" ] && subjects+=("$f")
        done
        if [ "${#subjects[@]}" -gt 0 ]; then
            check "GitHub build provenance attestations" gh attestation verify "${subjects[@]}" --repo "$REPO"
        fi
    else
        echo "  SKIP: gh not installed; cannot verify provenance attestations"
    fi
fi

echo "=== Summary: $checks passed, $failures failed ==="
exit "$failures"
