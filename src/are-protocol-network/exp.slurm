#!/bin/bash
#SBATCH --partition=cpu-large
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=24
#SBATCH --mem=100G
#SBATCH --time=02:00:00
#SBATCH --output=logs/%x-%j.out
#SBATCH --error=logs/%x-%j.err

set -euo pipefail

cd "$SLURM_SUBMIT_DIR"
ulimit -Sn "$(ulimit -Hn)"
for file in bin/setup bin/client bin/evaluator bin/relay; do
    if [[ ! -x "$file" ]]; then
        echo "Build the network programs first: missing $file" >&2
        exit 1
    fi
done
SHARES="${SHARES:-184}"
output_dir="benchmark/phoenix"
# Slurm enforces the wall time for the entire job, including both partitions.
export ARE_TIMEOUT_SECONDS=0
if [[ "${1:-}" == --fixture ]] && (( $# == 4 || $# == 5 )); then
    fixture_name="${2##*/}"
    name=${fixture_name%.txt}
    options=(--port "$4" --fixture "$2" --fixture-shares "$SHARES")
    if (( $# == 5 )); then
        if [[ "$fixture_name" != distinct-* || ( "$5" != bitonic_sort && "$5" != byte_presence ) ]]; then
            echo "Expected a distinct fixture and bitonic_sort or byte_presence" >&2
            exit 2
        fi
        options+=(--fixture-distinct-method "$5")
        name+="-$5"
    fi
    partitions=("$3")
    if [[ "$3" == both ]]; then partitions=(unbal min_max_in); fi
    if [[ "${ARE_MULTI_NODE:-0}" == 1 ]]; then
        # The controller starts three disjoint steps inside this allocation.
        launcher=(python3 run_experiment.py --multi-node)
        output_dir="benchmark/phoenix-multinode"
    else
        launcher=(srun --cpus-per-task="$SLURM_CPUS_PER_TASK" --cpu-bind=threads python3 run_experiment.py)
    fi
    status=0
    for partition in "${partitions[@]}"; do
        "${launcher[@]}" \
            --out "$output_dir/$name-$partition-$SLURM_JOB_ID" --fixture-partition "$partition" \
            "${options[@]}" || status=$?
    done
    exit "$status"
fi
if (( $# != 5 )); then
    echo "Usage: sbatch -A ACCOUNT exp.slurm CIRCUIT CLIENTS GATE_PARTITION OWNERS_DIR BASE_PORT" >&2
    echo "   or: sbatch -A ACCOUNT exp.slurm --fixture FIXTURE PARTITION_OR_BOTH BASE_PORT [DISTINCT_METHOD]" >&2
    exit 2
fi
circuit="$1"
clients="$2"
gate_partition="$3"
owners_file="$4/$circuit-$clients.txt"
base_port="$5"
if [[ ! -r "$owners_file" ]]; then
    echo "Missing ownership file: $owners_file" >&2
    exit 1
fi

K="${K:-8}"
D="${D:-2}"
NB="${NB:-8}"
mkdir -p "$output_dir"
run="$output_dir/$circuit-$clients-$gate_partition-$SLURM_JOB_ID"

printf 'Circuit=%s clients=%s gate_partition=%s K=%s D=%s NB=%s shares=%s\n' \
    "$circuit" "$clients" "$gate_partition" "$K" "$D" "$NB" "$SHARES"
setup_options=(
    --circuit "$circuit" --clients "$clients" --partition "$gate_partition"
    --K "$K" --D "$D" --NB "$NB" --shares "$SHARES" --input-owners "$owners_file"
)
if [[ "${ARE_SAMPLE_NOISE:-0}" == 1 ]]; then
    setup_options+=(--sample-noise)
fi
srun python3 run_experiment.py --out "$run" --port "$base_port" -- "${setup_options[@]}"
