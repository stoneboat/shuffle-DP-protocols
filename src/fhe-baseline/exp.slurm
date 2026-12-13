#!/bin/bash
#SBATCH --job-name=tfhe
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=12
#SBATCH --mem=100G
#SBATCH --time=48:00:00

set -euo pipefail
cd "$SLURM_SUBMIT_DIR"
if (( $# == 0 )); then
    echo "Submit from src/fhe-baseline and pass one or more shared fixture files" >&2
    exit 2
fi
binary="${TFHE_BIN:-$PWD/target/release/fhe-baseline}"
if [[ ! -x "$binary" ]]; then
    echo "Build or copy the release binary to $binary, or set TFHE_BIN to a shared executable" >&2
    exit 1
fi
export RAYON_NUM_THREADS="$SLURM_CPUS_PER_TASK"
mkdir -p benchmark/phoenix
srun --cpu-bind=threads "$binary" "benchmark/phoenix/tfhe-$SLURM_JOB_ID" \
    --distinct-method "${TFHE_DISTINCT_METHOD:-byte_presence}" fixtures "$@"
