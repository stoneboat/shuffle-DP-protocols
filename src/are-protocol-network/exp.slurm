#!/bin/bash
#SBATCH --partition=cpu-large
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=24
#SBATCH --mem=64G
#SBATCH --time=02:00:00
#SBATCH --output=logs/%x-%j.out
#SBATCH --error=logs/%x-%j.err

set -euo pipefail

cd "$SLURM_SUBMIT_DIR"
for file in bin/setup bin/client bin/evaluator bin/relay; do
    if [[ ! -x "$file" ]]; then
        echo "Build the network programs first: missing $file" >&2
        exit 1
    fi
done
for file in bin/lookup_12.mmap.bin bin/lookup_20.mmap.bin; do
    if [[ ! -s "$file" ]]; then
        echo "Generate the lookup tables first: missing $file" >&2
        exit 1
    fi
done

output_dir="benchmark/phoenix"
export OMP_NUM_THREADS="${OMP_NUM_THREADS:-1}"
if [[ "${1:-}" == --fixture ]] && (( $# == 4 )); then
    fixture_name="${2##*/}"
    srun --cpus-per-task="$SLURM_CPUS_PER_TASK" --cpu-bind=threads python3 run_experiment.py \
        --out "$output_dir/${fixture_name%.txt}-$3-$SLURM_JOB_ID" \
        --port "$4" --fixture "$2" --fixture-partition "$3" --fixture-shares "${SHARES:-2}"
    exit
fi
if (( $# != 5 )); then
    echo "Usage: sbatch -A ACCOUNT exp.slurm CIRCUIT CLIENTS GATE_PARTITION OWNERS_DIR BASE_PORT" >&2
    echo "   or: sbatch -A ACCOUNT exp.slurm --fixture FIXTURE GATE_PARTITION BASE_PORT" >&2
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
SHARES="${SHARES:-2}"
mkdir -p "$output_dir"
run="$output_dir/$circuit-$clients-$gate_partition-$SLURM_JOB_ID"

printf 'Circuit=%s clients=%s gate_partition=%s K=%s D=%s NB=%s shares=%s omp_threads_per_client=%s\n' \
    "$circuit" "$clients" "$gate_partition" "$K" "$D" "$NB" "$SHARES" "$OMP_NUM_THREADS"
setup_options=(
    --circuit "$circuit" --clients "$clients" --partition "$gate_partition"
    --K "$K" --D "$D" --NB "$NB" --shares "$SHARES" --input-owners "$owners_file"
)
if [[ "${ARE_SAMPLE_NOISE:-0}" == 1 ]]; then
    setup_options+=(--sample-noise)
fi
srun python3 run_experiment.py --out "$run" --port "$base_port" -- "${setup_options[@]}"
