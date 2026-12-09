# CPU FHE baseline for Balanced ARE

This Rust package benchmarks one encrypted selection or distinct-elements computation under a common TFHE-rs key. It runs the roles in one Linux process. The measured data, security scope, and feasibility conclusion are in [PREFLIGHT.md](PREFLIGHT.md).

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
taskset -c 0-11 cargo build --locked --release
taskset -c 0-11 cargo test --locked --release -- --test-threads=1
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
taskset -c 0-11 "$binary" "$run_root/shared" fixtures "$fixtures"/selection-*.txt "$fixtures"/distinct-*.txt
```

The designated holder packs the encrypted noise into its single upload. The evaluator adds encrypted unsigned Gumbel codes before argmax, or sign-extends and adds the encrypted Laplace code before releasing distinct count. It accepts binary selection vectors, widens selection sums before eight-bit overflow at 256 clients, and supports selection fixture sizes up to 768 clients with 10-bit noisy scores. Distinct counting still uses one comparison per pair. Start with 32 clients and pilot 64 before a larger distinct sweep. The CSV includes `fixture_id`, `upload_bytes_total` and `upload_bytes_max` to account for the larger noise-owner upload.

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

- **Key holder.** Generates the secret key, a compressed compact public key for clients and a compressed evaluation key for the evaluator. The evaluator installs the decompressed server key. Only the final encrypted index or signed count goes to the key holder for decryption.
- **Client.** Encrypts one ballot or byte using the common compact public key and sends one packed list. A ballot contains one Boolean per candidate and exactly one positive vote. Client-side validation is for honest inputs. The benchmark assumes an honest evaluator and clients and uses single-process role separation.
- **Evaluator.** Deserializes and expands each list, runs the native TFHE-rs integer workload, and serializes a single output ciphertext. The evaluator function takes submissions and fixed noise, with no secret key or plaintext votes. Packing applies to uploads. The final ciphertext uses ordinary bincode serialization.
- **Selection.** Sum each column of encrypted votes, widen the count before adding each eight-bit biased noise code, then compare and conditionally update the winning index. Strict greater-than keeps the lowest index on ties. The reference ARE sampler uses Gumbel scale 2 at ε = 1, adds 128, rounds and clips to [0, 255]. Fixtures use the first D codes of `[129, 127, 130, 126, 128, 128, 129, 131]`. The output is a zero-based index carried in a native encrypted byte. [ARE circuit](../are-protocol/circuits/build_dp_selection.h) · [ARE sampler](../are-protocol-network/evaluator.cpp)
- **Distinct elements.** Each client contributes an unsigned byte. For each position after the first, use encrypted equality against every predecessor, OR the matches, and sum the indicators for a first occurrence. This takes n(n−1)/2 comparisons with a data-independent schedule. It is intended for small n. Add the signed noise and return a single encrypted 16-bit count, including negative results. ARE samples unit-scale Laplace noise at ε = 1, rounds and clips to [−128, 127], then encodes it in two’s complement. Its sort circuit emits `(distinct − 1) + z` in two’s complement. Decode that signed result and add `1` to match the encrypted application release. The FHE fixture uses z = −4. [ARE sort circuit](../are-protocol/circuits/build_distinct_elements.h) · [ARE benchmark sampler](../are-protocol-network/setup.cpp)

The original preflight commands use public deterministic offsets. The shared-fixture command times encryption, expansion and encrypted arithmetic on the noise. The key holder still performs ordinary final decryption in the single-process harness. A deployment that requires hiding intermediate information from the decryptor needs a justified output-sanitization and decryption protocol. [Preflight security scope](PREFLIGHT.md#security-and-remaining-work)

## Parameters and measurements

TFHE-rs **1.4.3** uses its CPU integer backend with versioned V1_4 parameter aliases. The compute parameter is `V1_4_PARAM_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128`. Compact encryption and expansion use `V1_4_PARAM_PKE_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128` and `V1_4_PARAM_KEYSWITCH_PKE_TO_SMALL_MESSAGE_2_CARRY_2_KS_PBS_TUNIFORM_2M128`. The parameter set targets 128-bit security. The classic PBS parameter records a per-bootstrap failure estimate of 2^−129.581. A workload with B such bootstraps has a union bound of B × 2^−129.581 for these events. This preflight does not count bootstraps or certify a whole-circuit failure probability. [Pinned compute parameters](https://github.com/zama-ai/tfhe-rs/blob/4a2fb5e713694bd61bb32b9ce3dd4e34dd6791d6/tfhe/src/shortint/parameters/v1_4/classic/tuniform/p_fail_2_minus_128/ks_pbs.rs#L29-L48) · [TFHE-rs parameter guidance](https://docs.zama.org/tfhe-rs/fhe-computation/compute/parameters)

`setup.csv` records separate secret/public/evaluation key generation times, serialization and key loading time, total setup, thread count, compressed key bytes, and process peak RSS. One key setup serves all cases in a process.

`preflight.csv` records one row per checked case. `input_bits` is the ballot width or the distinct input width. Client time includes local validation, packed public-key encryption, and serialization. `eval_s` includes input deserialization, expansion, encrypted computation, and output serialization. `decrypt_s` includes output deserialization and decryption. All clients run sequentially in the harness, so `online_s` covers their cumulative work plus evaluation and decryption. Setup, warm-up, fixture creation, reference computation, and CSV writing occur outside this interval.

Upload, output and key sizes are actual lengths of serialized buffers. `upload_bytes_per_client` gives the size for a data-only holder. `upload_bytes_total` includes the holder that also supplies noise. Transport headers, network latency, key distribution fan-out and bandwidth are outside these measurements. Linux `VmHWM` is cumulative for the complete process, including setup and earlier cases.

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
