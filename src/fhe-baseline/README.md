# CPU FHE baseline for Balanced ARE

This Rust package runs Gaussian sum, selection, distinct counting (bitonic sort or byte presence), and LCB using the same private comparison fixtures as network ARE and Semi2k. Each client encrypts one upload under a common TFHE public key. The evaluator computes on ciphertexts and a designated key holder decrypts the final release. All three roles run in one Linux benchmark process. The archived selection and pairwise-distinct measurements are in [PREFLIGHT.md](PREFLIGHT.md).

## Build on PACE

Start in this directory on an allocated Linux x86-64 compute node. The recorded build used the system C compiler and linker and Rust 1.91.1. The following installs Rust and all crate/build caches in node-local storage. The first install and build need network access. On a later allocation, recreate the caches if the node changed.

```bash
export RUSTUP_HOME="/tmp/fhe-rustup-$USER"
export CARGO_HOME="/tmp/fhe-cargo-$USER"
export CARGO_TARGET_DIR="/tmp/fhe-target-$USER"
export RUSTUP_TOOLCHAIN=1.91.1
export PATH="$CARGO_HOME/bin:$PATH"
export CARGO_BUILD_JOBS=12 RAYON_NUM_THREADS=12
mkdir -p "$CARGO_HOME"
curl --proto '=https' --tlsv1.2 --fail --silent --show-error \
  https://sh.rustup.rs -o "$CARGO_HOME/rustup-init.sh"
sh "$CARGO_HOME/rustup-init.sh" -y --profile minimal \
  --no-modify-path --default-toolchain 1.91.1
cargo build --locked --release
cargo test --locked --release -- --test-threads=1
```

The measured node exposed 24 physical cores. CPUs 0–11 belong to one socket. Substitute 12 permitted CPU IDs if the allocation uses another affinity mask. The executable caps the Rayon pool at the lesser of 12 threads and the available affinity. Cargo uses the committed lockfile.

## Run and plot

Each invocation creates a **new** output directory, generates fresh keys, round-trips the public keys through serialization, runs an encrypted primitive check, then checks every decrypted workload result against its plaintext reference. The primitive check exercises public-key encryption, addition, equality, ordering, conditional selection and final decryption. No keys are written to disk.

```bash
run_root=$(mktemp -d /tmp/fhe-run.XXXXXX)
binary="$CARGO_TARGET_DIR/release/fhe-baseline"
taskset -c 0-11 "$binary" "$run_root/csv"                 # all 4- and 8-client cases
taskset -c 0-11 "$binary" "$run_root/csv/optional16" clients 16  # optional extension
# Individual alternatives
taskset -c 0-11 "$binary" "$run_root/selection" selection 4 8
taskset -c 0-11 "$binary" "$run_root/distinct" distinct 8
```

For the three-way experiment, pass the [shared fixtures](../../README.md#shared-inputs-for-are-mpc-and-fhe) to the release binary.

```bash
fixtures="$(cd ../../benchmark-inputs/shepherd-v1 && pwd)"
"$binary" "$run_root/shared" fixtures \
    "$fixtures/selection-n8-d8-r01.txt" "$fixtures/distinct-n8-r01.txt" \
    "$fixtures/gausssum-n8-r01.txt" "$fixtures/lcb-n8-d2-discrete-v3-r01.txt"
```

Generate missing fixtures once with `scripts/comparison_fixtures.py --reuse` as described in the repository README. The fixture runner evaluates each distinct fixture twice and records `distinct_circuit`. To run a single method, use `OUTPUT --distinct-method bitonic_sort fixtures FILE` or substitute `byte_presence`. The original small public-noise preflight commands default to bitonic sort. Selection widens scores to handle 1,024 clients and 255 possible units of noise without overflow.

On Phoenix, build on a compatible compute node. If the Cargo target is node-local, copy the resulting executable to shared project storage before submitting. From `src/fhe-baseline`:

```bash
mkdir -p target/release
# For the node-local CARGO_TARGET_DIR in the build example above
install -m 755 "$CARGO_TARGET_DIR/release/fhe-baseline" target/release/fhe-baseline
sbatch -A gts-vzikas3 -p cpu-medium --qos=inferno exp.slurm \
    "$fixtures/selection-n8-d8-r01.txt" "$fixtures/distinct-n8-r01.txt"
```

The job uses one node, 12 CPUs and one fresh key setup for the supplied files. Set `TFHE_BIN` to use a different shared binary or `TFHE_DISTINCT_METHOD` to select a single distinct method. For the shepherd comparison use the same fixture files on all three backends. Record the CPU model, thread count and encryption/partition or distinct method when reporting results.

Open `visualize.ipynb` in a Jupyter kernel with pandas and matplotlib. By default it reads the committed CSVs and writes `benchmark/fig/preflight.png`. With the existing PACE analysis kernel, this command plots a fresh run into the same temporary experiment directory.

```bash
module load anaconda3/2023.03
taskset -c 0 env OPENBLAS_NUM_THREADS=1 OMP_NUM_THREADS=1 MPLBACKEND=Agg \
  FHE_CSV_DIR="$run_root/csv" FHE_FIG_DIR="$run_root/fig" \
  jupyter nbconvert --to notebook --execute \
  --ExecutePreprocessor.kernel_name=shuffle-dp-are \
  --output "$run_root/visualize.ipynb" visualize.ipynb
```

## Roles and workload definitions

- **Key holder.** Generates a secret key, a compressed compact public key for clients, and a compressed evaluation key for the server. It receives the encrypted final release and decrypts it. This models one designated non-colluding key holder. Threshold key generation and partial decryptions would require a different implementation.
- **Client.** Encrypts one packed list containing its data and any noise it owns. The shared-fixture generator draws the noise once so all backends can replay identical inputs. The trusted harness reads the fixture outside the online timer. Client functions see their row and their assigned noise. A deployment must keep client inputs and the shared test files private from the evaluator and key holder.
- **Evaluator.** Expands the compact lists, computes with the server key, and sends the encrypted output to the key holder. LCB sends all authorized prefix ciphertexts in one serialized vector. The evaluator uses public dimensions and the noise ownership rule. All shared-fixture noise enters through encrypted uploads.
- **Selection.** Add encrypted biased Gumbel codes to the binary column counts and release the lowest index on a tie. Shared fixtures accept any binary vote vector. The deterministic preflight uses one-hot ballots and public offsets.
- **Distinct.** Bitonic sort counts changes between adjacent sorted bytes. Byte presence sets a bit for each occupied value in the 256-value domain and counts the set bits. Both accept one encrypted byte per client, add the designated holder’s signed eight-bit noise and release the same signed count. The archived pairwise timings describe the earlier algorithm.
- **Gaussian sum.** Sum the unsigned client values, add the designated holder’s encrypted signed Gaussian draw, and clamp the encrypted total to `[0, N × (2^K − 1)]` before release. Intermediate precision covers twice the maximum noiseless sum.
- **LCB.** Each round uploads its `d + d²` unsigned coordinates and one signed Fenwick-node noise draw per coordinate. Each released prefix includes precisely the noise from its Fenwick cover. The evaluator performs the signed modular reduction at the fixture’s release width before handing any ciphertext to the key holder. The v3 fixture records this width. The reader also handles archived v1 and v2 fixtures. TFHE uses native signed 16-, 32-, or 64-bit storage for these computations. A 22-bit release uses 32-bit storage and exposes only its sign-extended 22-bit value.

The single-process harness measures serialized payloads and cryptographic work. A deployed service needs authenticated transport and an authorized output-decryption policy. The existing caveat about circuit privacy of evaluated ciphertexts applies to every workload. [Preflight security scope](PREFLIGHT.md#security-and-remaining-work)

## Parameters and measurements

TFHE-rs **1.4.3** uses its CPU integer backend with versioned V1_4 parameter aliases. The compute parameter is `V1_4_PARAM_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128`. Compact encryption and expansion use `V1_4_PARAM_PKE_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128` and `V1_4_PARAM_KEYSWITCH_PKE_TO_SMALL_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128`. The parameter set targets 128-bit security. The classic PBS parameter records a per-bootstrap failure estimate of 2^−129.581. A workload with B such bootstraps has a union bound of B × 2^−129.581 for these events. This preflight does not count bootstraps or certify a whole-circuit failure probability. [Pinned compute parameters](https://github.com/zama-ai/tfhe-rs/blob/4a2fb5e713694bd61bb32b9ce3dd4e34dd6791d6/tfhe/src/shortint/parameters/v1_4/classic/tuniform/p_fail_2_minus_128/ks_pbs.rs#L29-L48) · [TFHE-rs parameter guidance](https://docs.zama.org/tfhe-rs/fhe-computation/compute/parameters)

`setup.csv` records separate secret/public/evaluation key generation times, serialization and key loading time, total setup, thread count, compressed key bytes, and process peak RSS. One key setup serves all cases in a process.

`preflight.csv` records one row per checked case. `input_bits` counts each client’s data bits before noise. Scalar releases are integers and LCB releases are quoted JSON arrays in round and coordinate order. Client time includes local validation, packed public-key encryption, and serialization. `eval_s` includes input deserialization, expansion, encrypted computation, and output serialization. `decrypt_s` includes output deserialization and decryption. All clients run sequentially in the harness, so `online_s` covers their cumulative work plus evaluation and decryption. Setup, warm-up, fixture creation, reference computation, and CSV writing occur outside this interval.

`clients.csv` records encryption time, upload bytes and the number of noise words for each holder. `online_payload_bytes` sums all client uploads and the evaluator-to-key-holder release. Setup key sizes are separate. Transport time is outside this single-host measurement.

Upload, output and key sizes are actual lengths of serialized buffers. `upload_bytes_per_client` gives the ordinary holder’s upload size. For LCB each such upload includes that round’s noise. `upload_bytes_total` includes the holder that also supplies noise. Transport headers, network latency, key distribution fan-out and bandwidth are outside these measurements. Linux `VmHWM` is cumulative for the complete process, including setup and earlier cases.

## Optional check against the original ARE circuits

`checks/are_reference.cpp` evaluates the same nine public fixtures using the repository's original circuit builders and Boolean evaluator. It runs separately from the Rust build and timing harness. On a machine with the ARE dependencies installed, set `MCL_DIR` and `EMP_DIR` to their installation prefixes (each contains `include` and `lib`), then run from this directory.

```bash
check_dir=$(mktemp -d /tmp/fhe-are-check.XXXXXX)
taskset -c 1 g++ -std=c++17 -O1 -maes -mpclmul -mssse3 \
  -I../are-protocol -I../are-protocol/ot -I"$MCL_DIR/include" -I"$EMP_DIR/include" \
  checks/are_reference.cpp "$MCL_DIR/lib/libmcl.a" -L"$EMP_DIR/lib" \
  -Wl,-rpath,"$EMP_DIR/lib" -lemp-tool -lcrypto -lpthread -o "$check_dir/check"
taskset -c 1 "$check_dir/check"
```
