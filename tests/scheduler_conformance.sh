#!/usr/bin/env bash
# Shared scheduler conformance suite.
# Runs the same programs through the portable C99 scheduler and the native
# backend (which currently delegates custom scheduler modes to the C99 runtime).
# Usage: bash tests/scheduler_conformance.sh [build/rime]
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_DIR" || exit 1

RIME="${1:-./build/rime}"
if [ ! -x "$RIME" ]; then
    echo "error: compiler not executable: $RIME" >&2
    exit 1
fi

PASS=0
FAIL=0
TMP="$(mktemp -d /tmp/rime_sched_conf_XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

pass() {
    echo "  PASS: $1"
    PASS=$((PASS + 1))
}

fail() {
    echo "  FAIL: $1"
    FAIL=$((FAIL + 1))
}

run_limited() {
    if command -v timeout >/dev/null 2>&1; then
        timeout 60 "$@"
    else
        "$@"
    fi
}

MODES=(
    "pthread|"
    "coop-seed1|--scheduler=coop --scheduler-seed=1"
    "workers-2|--scheduler=workers --workers=2"
)

run_case() {
    local name="$1"
    local file="$2"
    local expected="$3"
    local allow_fallback="${4:-0}"
    local backend_name backend_flag mode_name mode_flags
    for backend_name in c99 native; do
        if [ "$backend_name" = "c99" ]; then
            backend_flag="--no-native"
        else
            backend_flag="--native"
        fi
        for entry in "${MODES[@]}"; do
            mode_name="${entry%%|*}"
            mode_flags="${entry#*|}"
            local out rc
            set +e
            # shellcheck disable=SC2086
            out="$(run_limited "$RIME" run "$file" $backend_flag $mode_flags 2>"$TMP/err")"
            rc=$?
            if [ "$rc" -eq 0 ] && [ "$out" = "$expected" ]; then
                pass "$name [$backend_name/$mode_name]"
            else
                fail "$name [$backend_name/$mode_name] rc=$rc got [$out] expected [$expected] stderr [$(cat "$TMP/err")]"
            fi
            if [ "${RIME_REQUIRE_NATIVE_SCHEDULER:-0}" = "1" ] \
               && [ "$backend_name" = "native" ] && [ "$mode_name" != "pthread" ] \
               && [ "$allow_fallback" != "1" ] \
               && grep -q "uses the portable C99 runtime" "$TMP/err"; then
                fail "$name [$backend_name/$mode_name] unexpectedly used the C99 scheduler runtime"
            fi
        done
    done
}

echo "=== Scheduler conformance ==="

run_case "async await"             tests/scheduler_async.rime                  $'42'
run_case "blocking accept"         tests/scheduler_blocking.rime               $'1\n7' 1
run_case "channel stress"          tests/scheduler_stress.rime                 $'2001000\n20000'
run_case "lazy future"             tests/integration/lazy_async.rime           $'made\n2\n20\n1\n10\ndone'
run_case "channel close"           tests/conformance/channel_close.rime        $'33'
run_case "scope teardown"          tests/conformance/scope_teardown.rime       $'3000'
run_case "worker pool"             tests/conformance/worker_pool.rime          $'6' 1
run_case "lazy early return"       tests/conformance/lazy_early_return.rime    $'5\nwork\n1'

# Deterministic seeding: the same seed must produce identical output.
set +e
DET_A="$(run_limited "$RIME" run tests/scheduler_stress.rime --no-native --scheduler=coop --scheduler-seed=777 2>/dev/null)"
DET_A_RC=$?
DET_B="$(run_limited "$RIME" run tests/scheduler_stress.rime --no-native --scheduler=coop --scheduler-seed=777 2>/dev/null)"
DET_B_RC=$?
if [ "$DET_A_RC" -eq 0 ] && [ "$DET_B_RC" -eq 0 ] && [ "$DET_A" = "$DET_B" ]; then
    pass "deterministic seed repeats exact output"
else
    fail "deterministic seed repeats exact output (first=[$DET_A] second=[$DET_B])"
fi

# Native scheduler deterministic seeding (non-blocking program must not fall back).
set +e
DET_N_A="$(run_limited "$RIME" run tests/scheduler_stress.rime --native --scheduler=coop --scheduler-seed=777 2>"$TMP/det_n.err")"
DET_N_A_RC=$?
DET_N_B="$(run_limited "$RIME" run tests/scheduler_stress.rime --native --scheduler=coop --scheduler-seed=777 2>>"$TMP/det_n.err")"
DET_N_B_RC=$?
if [ "$DET_N_A_RC" -eq 0 ] && [ "$DET_N_B_RC" -eq 0 ] \
   && [ "$DET_N_A" = "$DET_N_B" ] \
   && ! grep -q "uses the portable C99 runtime" "$TMP/det_n.err"; then
    pass "deterministic seed repeats exact output (native)"
else
    fail "deterministic seed repeats exact output (native) first=[$DET_N_A] second=[$DET_N_B] stderr=[$(cat "$TMP/det_n.err")]"
fi

echo "=== Summary: $PASS passed, $FAIL failed ==="
[ "$FAIL" -eq 0 ]
