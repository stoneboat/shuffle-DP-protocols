#!/usr/bin/env bash
# Run from a Phoenix shell with GCC, Python and Cargo on PATH.
set -euo pipefail
cd "$(dirname "$0")/.."
sizes=(8 16 32 64 128 256 512 1024)
fixtures="$PWD/benchmark-inputs/shepherd-v1"
mp_spdz="$PWD/src/mpc-baseline/.local/mp-spdz-0.4.4"
account=gts-vzikas3
export SODIUM_PREFIX="$PWD/src/utils/libsodium/install"
export PKG_CONFIG_PATH="$SODIUM_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export LD_LIBRARY_PATH="$SODIUM_PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

case "${1:-}" in
    build)
        unset SODIUM_CFLAGS SODIUM_LIBS
        if [[ ! -f "$SODIUM_PREFIX/include/sodium/crypto_aead_aegis128l.h" ]]; then
            bash scripts/install_libsodium.sh "$SODIUM_PREFIX"
        fi
        make -C src/are-protocol-network -B -j4 ARCH=x86-64-v3 all test
        make -C src/secure-shuffler -B test
        python3 scripts/comparison_fixtures.py --reuse --out "$fixtures" \
            --clients "${sizes[@]}" --candidates 8 --lcb-dimension 2 --repetitions 1
        bash src/mpc-baseline/scripts/install_mpspdz.sh "$mp_spdz"
        cd src/fhe-baseline
        export CARGO_TARGET_DIR="$PWD/target"
        cargo build --release --locked -j4
        cargo test --release --locked -j4 -- --test-threads=1
        ;;
    preview|are)
        action=--test-only
        if [[ $1 == are ]]; then action=--submit; fi
        python3 src/are-protocol-network/submit_multinode.py --account "$account" \
            --clients "${sizes[@]}" --time 01:00:00 "$action"
        ;;
    mpc)
        cd src/mpc-baseline
        export MPC_NETWORKS="lan wan" MPC_CLIENT_COUNTS="${sizes[*]}" MPC_REPETITIONS=1
        sbatch -A "$account" -q inferno -p cpu-small -t 03:00:00 exp.slurm "$mp_spdz" "$fixtures"
        ;;
    fhe)
        cd src/fhe-baseline
        export TFHE_BIN="$PWD/target/release/fhe-baseline" TFHE_DISTINCT_METHOD=byte_presence
        for n in "${sizes[@]}"; do
            sbatch -A "$account" -q inferno -p cpu-medium -J "tfhe-n$n" exp.slurm \
                "$fixtures/gausssum-n${n}-r01.txt" "$fixtures/selection-n${n}-d8-r01.txt" \
                "$fixtures/distinct-n${n}-r01.txt" "$fixtures/lcb-n${n}-d2-discrete-v3-r01.txt"
        done
        ;;
    *)
        echo "Usage: bash scripts/phoenix.sh build|preview|are|mpc|fhe" >&2
        exit 2
        ;;
esac
