#!/bin/bash
#SBATCH --job-name=are-mpc
#SBATCH --partition=cpu-large
#SBATCH --array=0-3
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=12
#SBATCH --mem=100G
#SBATCH --time=00:30:00
#SBATCH --output=mpc-%A_%a.out
#SBATCH --error=mpc-%A_%a.err

set -euo pipefail
if (( $# < 1 || $# > 2 )); then
    echo "Usage from src/mpc-baseline: sbatch -A ACCOUNT exp.slurm MP-SPDZ_DIRECTORY [FIXTURE_DIRECTORY]" >&2
    exit 2
fi

cd "$SLURM_SUBMIT_DIR"
workloads=(selection distinct gausssum lcb)
workload="${workloads[$SLURM_ARRAY_TASK_ID]}"
mp_spdz="$1"
if [[ ! -x "$mp_spdz/semi2k-party.x" || ! -f "$mp_spdz/compile.py" ]]; then
    echo "Missing the MP-SPDZ compiler or Semi2k executable in $mp_spdz" >&2
    exit 1
fi

workload_options=(--bit-width "${MPC_BIT_WIDTH:-8}" --noise-bits "${MPC_NOISE_BITS:-8}"
                  --lcb-dimension "${MPC_LCB_DIMENSION:-2}")
if (( $# == 2 )); then
    if [[ ! -d "$2" ]]; then
        echo "Missing shared fixture directory: $2" >&2
        exit 2
    fi
    defaults="8 16 32 64 128"
    workload_options+=(--fixture-dir "$2")
elif [[ "$workload" == gausssum || "$workload" == lcb ]]; then
    defaults="8 16"
    workload_options+=(--noise-owner "${MPC_NOISE_OWNER:-0}")
else
    echo "Pass the shared fixture directory as the second argument for $workload" >&2
    exit 2
fi
read -r -a clients <<< "${MPC_CLIENT_COUNTS:-$defaults}"
read -r -a candidates <<< "${MPC_SELECTION_CANDIDATES:-8}"
read -r -a networks <<< "${MPC_NETWORKS:-local}"
output="${MPC_OUTPUT_DIR:-benchmark/phoenix}/$SLURM_ARRAY_JOB_ID/$workload"
printf 'Workload=%s clients=%s repetitions=%s output=%s\n' \
    "$workload" "${clients[*]}" "${MPC_REPETITIONS:-3}" "$output"

srun --cpus-per-task="$SLURM_CPUS_PER_TASK" --cpu-bind=threads python3 scripts/benchmark.py \
    --mp-spdz "$mp_spdz" --output "$output" --workloads "$workload" \
    --clients "${clients[@]}" --candidates "${candidates[@]}" --repetitions "${MPC_REPETITIONS:-3}" \
    --networks "${networks[@]}" --ready-clients "${workload_options[@]}"
