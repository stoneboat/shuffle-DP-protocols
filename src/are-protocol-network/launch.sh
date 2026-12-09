#!/bin/bash
set -euo pipefail

if (( $# < 3 )); then
    echo "Usage: launch.sh N PORT CIRCUIT --input-owners FILE [setup options]" >&2
    exit 1
fi
N="$1"
PORT="$2"
CIRCUIT="$3"
shift 3

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"
mkdir -p benchmark/runs
exec python3 run_experiment.py --out "benchmark/runs/$CIRCUIT-$N-$PORT-$(date +%Y%m%d-%H%M%S)" \
    --port "$PORT" -- --clients "$N" --circuit "$CIRCUIT" "$@"
