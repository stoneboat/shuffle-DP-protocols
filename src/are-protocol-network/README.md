# ARE Network Protocol - Unbalanced and Balanced

We provide an end-to-end C++ proof-of-concept implementation built on the BN254 pairing curve and emp-toolkit’s half-gates garbling.

Each ARE experiment consists of one analyzer, one secure shuffler and *n* client processes communicating over TCP. Each client sends its garbled tables and masked ARE encodings directly to the analyzer and its encrypted mask shares to the shuffler. The analyzer decrypts and aggregates the shuffled shares and evaluates the circuit. We assume the shuffler is trusted.

The analyzer runs as `evaluator` and the shuffler as `relay`. In Balanced ARE (`min_max_in`), each client garbles its own subcircuit. In unbalanced ARE (`unbal`), client 0 garbles the entire circuit. Both modes use the same input routing, whole-label oblivious transfer, mask sharing and sparse encoding.

Run these commands from the repository root.

## Dependencies

Use Linux on a CPU with x86-64-v3 and AES support, GCC 12 with OpenMP, Make, CMake, Git, curl, pkg-config, OpenSSL development headers, and Python 3.9 or later.

Install mcl, EMP-tool, and libsodium once. Skip any libraries already installed at the paths below.

```bash
mkdir -p src/utils
git clone --depth 1 --branch v3.08 https://github.com/herumi/mcl.git src/utils/mcl
git clone --depth 1 --branch 0.3.0 https://github.com/emp-toolkit/emp-tool.git src/utils/emp-tool

cmake -S src/utils/mcl -B src/utils/mcl/build \
  -DCMAKE_INSTALL_PREFIX="$PWD/src/utils/mcl/install"
cmake --build src/utils/mcl/build -j2
cmake --install src/utils/mcl/build
cmake -S src/utils/emp-tool -B src/utils/emp-tool/build \
  -DCMAKE_INSTALL_PREFIX="$PWD/src/utils/emp-tool/install" -DCRYPTO_IN_CIRCUIT=OFF
cmake --build src/utils/emp-tool/build --target emp-tool -j2
cmake --install src/utils/emp-tool/build
bash scripts/install_libsodium.sh "$PWD/src/utils/libsodium/install"
```

Build the network programs from the same directory.

```bash
make -C src/are-protocol-network -j4 ARCH=x86-64-v3
```

## Common input files

Use Python to generate one input file per workload for eight clients. The MPC and TFHE examples use the same files.

```bash
python3 scripts/comparison_fixtures.py --out benchmark-inputs/shepherd-v1 \
  --clients 8 --repetitions 1 --reuse
```

Each file contains synthetic client data, the sampled noise, and the expected answer. With `--reuse`, the script keeps existing files and generates missing ones. Choose a new directory to sample fresh data and noise.

## Run locally

This example runs Distinct Elements with eight clients. The launcher starts all clients, the shuffler, and the analyzer on the same machine. It uses ports 24000–24016. If those are busy, change the starting port.

```bash
out=$(mktemp -d)
OMP_NUM_THREADS=1 python3 src/are-protocol-network/run_experiment.py \
  --port 24000 --out "$out/balanced" \
  --fixture benchmark-inputs/shepherd-v1/distinct-n8-r01.txt
```

The launcher checks the answer and writes the results to `$out/balanced`. For the single-garbler comparison, repeat the command with `--fixture-partition unbal` and `--out "$out/unbalanced"`.

### Run all four workloads locally

The ARE launcher runs one input file and one mode at a time. This loop runs all four workloads in both modes, saving each run in a separate directory.

```bash
out=$(mktemp -d)
echo "Results will be saved in $out"
python3 scripts/comparison_fixtures.py --out benchmark-inputs/shepherd-v1 \
  --clients 8 --repetitions 1 --reuse > "$out/inputs.txt"

while IFS= read -r input; do
  name=$(basename "$input" .txt)
  for mode in unbal min_max_in; do
    OMP_NUM_THREADS=1 python3 src/are-protocol-network/run_experiment.py \
      --port 24000 --fixture "$input" --fixture-partition "$mode" \
      --out "$out/$name-$mode"
  done
done < "$out/inputs.txt"
```

For more sizes, change `--clients 8` to `--clients 8 16 32`. On Phoenix we used `8 16 32 64 128 256 512 1024`. The [MPC](../mpc-baseline/README.md) and [FHE](../fhe-baseline/README.md) launchers can process several cases in one command using the same input files.

## Experimental setup on Phoenix

We used Slurm and a checkout shared by all compute nodes. Install the [C++ dependencies](#dependencies) and make sure the [MPC](../mpc-baseline/README.md) and [FHE](../fhe-baseline/README.md) prerequisites are available.

On another cluster, adapt the module names below and the account, partitions, and QoS in [phoenix.sh](../../scripts/phoenix.sh) and [submit_multinode.py](submit_multinode.py). Update the partition check in [multinode.py](multinode.py) too.

```bash
module load gcc/12.3.0 anaconda3/2023.03
bash scripts/phoenix.sh build
bash scripts/phoenix.sh preview
```

The build generates or reuses common input files for all four workloads. The preview requests scheduling estimates for ARE. Run the following commands once to submit 32 paired ARE jobs, four MPC array tasks, and eight TFHE jobs.

```bash
bash scripts/phoenix.sh are
bash scripts/phoenix.sh mpc
bash scripts/phoenix.sh fhe
```

Each ARE job runs both modes on the same input file. Each client gets one CPU. The shuffler and analyzer each get a separate node.

After the jobs finish, enter the first job ID from this set of runs. The collector uses pandas and keeps the latest attempt for each case. It writes the new CSVs to a separate directory so you can keep the [included measurements](../../outputs/merged/).

```bash
read -r -p "First job ID? " first
out=$(mktemp -d)
python3 scripts/collect_results.py --first-job "$first" --out "$out/outputs/merged" &&
  tar -czf "$out/phoenix-results.tar.gz" -C "$out" outputs/merged
echo "$out"
```

To plot the new results, extract the archive at the root of a separate checkout and run the [notebook](visualize_network.ipynb).

## Measurements

Each ARE run saves `setup.csv`, `online.csv`, and `clients.csv`. Use `client_cpu_s` for client computation including encryption and `wire_total_bytes` for upload. The `online_wall_seconds` timer runs from the start signal through the analyzer's final answer. Input generation, setup, and connection establishment happen before timing starts.

## Circuit measurements

The [local tests](../../README.md#local-tests) check wire routing and cleartext outputs on synthetic inputs. Omit `--sizes` from the circuit check to test all 64 configurations. The `above_120pct` column reports whether the busiest partition exceeds 120% of the mean AND count. The partitioner uses a search window around cumulative AND targets, so individual partitions can exceed that level.

To compare partitioning strategies or inspect a single circuit, run

```bash
python3 src/are-protocol-network/plot_partitions.py
src/are-protocol-network/bin/setup --partition-stats --circuit distinct --clients 128
src/are-protocol-network/bin/setup --circuit-stats --circuit lcb --clients 128 --D 2 --K 8
```

The supplemental partition study counts each incoming wire once per consuming partition after primary inputs are routed separately. The script regenerates `benchmark/circuit-split-strategies.csv` and its PNG from `bin/setup`. Fanout statistics distinguish input pins from consuming gates. These commands run locally without keys or sockets.
