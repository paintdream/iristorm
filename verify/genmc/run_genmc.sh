#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
SRC_DIR="$REPO_ROOT/src"

MODEL="rc11"
TESTS=()
CLANGXX="${CLANGXX:-clang++}"
OPT="${OPT:-opt-19}"
GENMC="${GENMC:-genmc}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --model|-m) MODEL="$2"; shift 2 ;;
        --test|-t) TESTS+=("$2"); shift 2 ;;
        *) TESTS+=("$1"); shift ;;
    esac
done

if [[ ${#TESTS[@]} -eq 0 ]]; then
    for f in "$SCRIPT_DIR"/test_*.cpp; do
        TESTS+=("$(basename "$f")")
    done
fi

count=0
for t in "${TESTS[@]}"; do
    test_path="$t"
    if [[ ! -f "$test_path" ]]; then
        test_path="$SCRIPT_DIR/$t"
    fi
    name="$(basename "$test_path" .cpp)"
    extra_flags="$(grep -m1 -E '^[[:space:]]*//[[:space:]]*GENMC_FLAGS:' "$test_path" | sed -E 's/^[[:space:]]*\/\/[[:space:]]*GENMC_FLAGS:[[:space:]]*//' | tr -d '\r' || true)"

    echo "=== Running GenMC (--$MODEL): $name ==="
    "$CLANGXX" -std=c++17 -O0 -Xclang -disable-O0-optnone -fno-exceptions -fno-use-cxa-atexit \
        -emit-llvm -S -I"$SRC_DIR" -I"$SCRIPT_DIR" "$test_path" -o "/tmp/${name}_raw.ll"
    "$OPT" -S -inline-threshold=10000 \
        -passes='cgscc(inline),function(lower-constant-intrinsics,sroa,sccp,simplifycfg,dce)' \
        "/tmp/${name}_raw.ll" -o "/tmp/${name}_opt.ll"
    python3 "$SCRIPT_DIR/lower_mem_intrinsics.py" "/tmp/${name}_opt.ll" "/tmp/${name}.ll"
    # shellcheck disable=SC2086
    "$GENMC" "--$MODEL" --disable-estimation $extra_flags "/tmp/${name}.ll"
    count=$((count + 1))
done

echo "ALL $count GENMC TESTS PASSED (--$MODEL)."
