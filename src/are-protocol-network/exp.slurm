#!/bin/bash
#SBATCH --output=logs/%x-%j.out
#SBATCH --error=logs/%x-%j.err

set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
ulimit -Sn "$(ulimit -Hn)"
fixture=$1
port=$2
name=$(basename "$fixture" .txt)
options=()
if [[ "$name" == distinct-* ]]; then
    method=${3:-byte_presence}
    name+="-$method"
    options+=(--fixture-distinct-method "$method")
fi

# Slurm limits the entire paired run. Save either successful result independently.
status=0
for partition in unbal min_max_in; do
    python3 run_experiment.py --multi-node --timeout 0 --port "$port" \
        --fixture "$fixture" --fixture-partition "$partition" "${options[@]}" \
        --out "benchmark/phoenix-multinode/$name-$partition-$SLURM_JOB_ID" || status=$?
done
exit "$status"
