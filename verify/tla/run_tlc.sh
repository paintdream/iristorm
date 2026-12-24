#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
JAR_PATH="${TLA2TOOLS_JAR:-$HOME/.cache/iris-verify/tla2tools.jar}"
WORKERS=4
RUN_ALL=0
CONFIG=""
SPEC_OVERRIDE=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --all|-a) RUN_ALL=1; shift ;;
        --workers|-w) WORKERS="$2"; shift 2 ;;
        --jar) JAR_PATH="$2"; shift 2 ;;
        --spec) SPEC_OVERRIDE="$2"; shift 2 ;;
        --config|-c) CONFIG="$2"; shift 2 ;;
        *) CONFIG="$1"; shift ;;
    esac
done

if [[ ! -f "$JAR_PATH" ]]; then
    mkdir -p "$(dirname "$JAR_PATH")"
    echo "Downloading tla2tools.jar to $JAR_PATH ..."
    curl -fSL "https://github.com/tlaplus/tlaplus/releases/latest/download/tla2tools.jar" -o "$JAR_PATH"
fi

run_cfg() {
    local cfg_path="$1"
    local cfg_name
    cfg_name="$(basename "$cfg_path" .cfg)"
    local spec_path="$SPEC_OVERRIDE"

    if [[ -z "$spec_path" ]]; then
        if [[ -f "$SCRIPT_DIR/${cfg_name}.tla" ]]; then
            spec_path="$SCRIPT_DIR/${cfg_name}.tla"
        elif [[ "$cfg_name" == iris_warp_2warp* ]]; then
            spec_path="$SCRIPT_DIR/iris_warp_2warp.tla"
        elif [[ "$cfg_name" == iris_worker_wake* ]]; then
            spec_path="$SCRIPT_DIR/iris_worker_wake.tla"
        else
            spec_path="$SCRIPT_DIR/iris_warp.tla"
        fi
    elif [[ ! -f "$spec_path" ]]; then
        spec_path="$SCRIPT_DIR/$spec_path"
    fi

    local meta_dir="/tmp/tlc_meta_${cfg_name}"
    rm -rf "$meta_dir"
    echo "=== Running TLC: spec=$spec_path cfg=$cfg_path workers=$WORKERS ==="
    java -Xmx4G -XX:+UseParallelGC -cp "$JAR_PATH" tlc2.TLC \
        -workers "$WORKERS" \
        -deadlock \
        -cleanup \
        -metadir "$meta_dir" \
        -config "$cfg_path" \
        "$spec_path"
}

if [[ "$RUN_ALL" -eq 1 || -z "$CONFIG" ]]; then
    count=0
    for cfg in "$SCRIPT_DIR"/*.cfg; do
        run_cfg "$cfg"
        count=$((count + 1))
    done
    echo "ALL $count TLC CONFIGS PASSED."
else
    if [[ -f "$CONFIG" ]]; then
        run_cfg "$CONFIG"
    else
        run_cfg "$SCRIPT_DIR/$CONFIG"
    fi
fi
