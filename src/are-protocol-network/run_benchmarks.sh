#!/bin/bash
# Run networked protocol benchmarks for one (circuit, partition_mode) pair.
# Designed to be invoked once per slurm task — the heavy circuits (lcb, distinct)
# are split across 4 partition_mode jobs each so the total wall clock fits.
#
# Usage:
#   bash run_benchmarks.sh CIRCUIT PARTITION_MODE [N_MIN] [N_MAX] [BASE_PORT]
#
# Examples:
#   bash run_benchmarks.sh lcb topo_bal      8 512 20500
#   bash run_benchmarks.sh distinct min_max_in 8 512 21000
#
# CIRCUIT        ∈ {gausssum, select, lcb, distinct, bitonic, treemech, ...}
# PARTITION_MODE ∈ {topo_bal, unbal, nonxor_bal, min_cut, min_max_in}
#
# Each invocation writes its own CSV so parallel slurm tasks don't clobber:
#   benchmark/csv/audit_<circuit>_<partition>.csv
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

CIRCUIT="${1:?usage: run_benchmarks.sh CIRCUIT PARTITION_MODE [N_MIN] [N_MAX] [BASE_PORT]}"
PARTITION="${2:?usage: run_benchmarks.sh CIRCUIT PARTITION_MODE [N_MIN] [N_MAX] [BASE_PORT]}"
N_MIN="${3:-8}"
N_MAX="${4:-512}"
BASE_PORT="${5:-20500}"
INPUT_OWNERS="${INPUT_OWNERS:?Set INPUT_OWNERS to the file or directory of public input owners}"

OUTPUT_DIR="benchmark/csv"
mkdir -p "$OUTPUT_DIR"
CSV="${OUTPUT_DIR}/audit_${CIRCUIT}_${PARTITION}.csv"

# Use all cores granted by the scheduler for OpenMP-parallel encoding loops.
# SLURM_CPUS_PER_TASK is set by `--cpus-per-task`; fall back to nproc otherwise.
export OMP_NUM_THREADS="${OMP_NUM_THREADS:-${SLURM_CPUS_PER_TASK:-$(nproc)}}"

run_dir="$(mktemp -d "${OUTPUT_DIR}/${CIRCUIT}_${PARTITION}.XXXXXX")"
first=1
for (( n=2; n<=N_MAX; n*=2 )); do
    if (( n < N_MIN )); then continue; fi
    case_dir="$run_dir/$n"
    setup_options=(
        --circuit "$CIRCUIT" --partition "$PARTITION" --clients "$n"
        --K "${K:-8}" --D "${D:-2}" --NB "${NB:-8}" --shares "${SHARES:-184}" --input-owners "$INPUT_OWNERS"
    )
    if [[ "${ARE_SAMPLE_NOISE:-0}" == 1 ]]; then
        setup_options+=(--sample-noise)
    fi
    python3 run_experiment.py --out "$case_dir" --port "$BASE_PORT" -- "${setup_options[@]}"
    if (( first )); then
        cp "$case_dir/clients.csv" "$run_dir/clients.csv"
        cp "$case_dir/online.csv" "$run_dir/online.csv"
        first=0
    else
        tail -n +2 "$case_dir/clients.csv" >> "$run_dir/clients.csv"
        tail -n +2 "$case_dir/online.csv" >> "$run_dir/online.csv"
    fi
done
if (( first )); then
    echo "No power-of-two client counts in [$N_MIN, $N_MAX]" >&2
    exit 1
fi
mv "$run_dir/clients.csv" "$CSV"
echo "Results in $CSV and $run_dir/online.csv"
