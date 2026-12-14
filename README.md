# Balanced ARE for shuffle differential privacy

Clients garble circuit partitions and send masked encodings to an evaluator. A separate shuffler mixes encrypted mask shares. The evaluator combines both uploads and releases the noisy answer. The benchmark assumes honest clients and a shuffler that does not collude with the evaluator.

[Network ARE](src/are-protocol-network) · [Shuffler](src/secure-shuffler) · [Semi2k](src/mpc-baseline) · [TFHE](src/fhe-baseline)

## Check the paper results

Run from the repository root with Python 3.9 or later. These checks use the standard library and do not need a cluster.

```bash
python3 -B -m unittest discover -s tests
python3 -B scripts/verify_paper.py
```

The [nine merged CSVs](outputs/merged) form one Phoenix sweep. The checker verifies 160 releases across 32 input cases, checks the client and server records, and recomputes all 88 values in Tables 1–3 and Figure 7. Table 1 compares each mode's maximum client cost. Table 2 uses online elapsed time. Table 3 sums the selected server phases for each system.

To regenerate the plots, install the notebook dependencies with `python3 -m pip install -r requirements.txt` and run [visualize_network.ipynb](src/are-protocol-network/visualize_network.ipynb) from top to bottom in Jupyter.

| Paper figure | Output |
|---|---|
| 3 · Gaussian sum | [Client scaling](src/are-protocol-network/benchmark/scaling-gaussian-sum-min_max_in.pdf) |
| 4 · Selection | [Client scaling](src/are-protocol-network/benchmark/scaling-selection-min_max_in.pdf) |
| 5 · Distinct elements | [Client scaling](src/are-protocol-network/benchmark/scaling-distinct-elements-min_max_in.pdf) |
| 6 · Linear contextual bandits | [Client scaling](src/are-protocol-network/benchmark/scaling-linear-contextual-bandits-min_max_in.pdf) |
| 7 · Shuffler and analyzer | [Time breakdown](src/are-protocol-network/benchmark/are-end-to-end.pdf) |

The notebook also shows an [average client breakdown](src/are-protocol-network/benchmark/avg-breakdown.pdf) and a [partition comparison](src/are-protocol-network/benchmark/circuit-split-strategies.png). The separate [partition counts](src/are-protocol-network/benchmark/circuit-split-strategies.csv) come from public circuit structure. See the [network README](src/are-protocol-network/README.md#circuit-measurements) to regenerate them.

Both ARE modes use the same sparse input routing, whole-label OT and mask sharing. In `unbal`, client 0 garbles every gate. In `min_max_in`, a greedy heuristic partitions the circuit. It uses a search window around cumulative AND targets and provisional input locations. The final boundary statistic counts distinct gate-output wires per consuming partition after routing primary inputs separately. The search window does not guarantee a hard per-client load bound.

## First build on Linux x86-64

Use GCC 12 with OpenMP, CMake, Make, Git, curl, OpenSSL with development headers, pkg-config, Python 3.9+, Rust 1.91.1 and Cargo. The MPC benchmark also needs `xz`, `taskset` and GNU time at `/usr/bin/time`. Build mcl and EMP with the commands below if they are missing from `src/utils`.

```bash
mkdir -p src/utils
git clone --depth 1 --branch v3.08 https://github.com/herumi/mcl.git src/utils/mcl
git clone --depth 1 --branch 0.3.0 https://github.com/emp-toolkit/emp-tool.git src/utils/emp-tool

MCL_DIR="$PWD/src/utils/mcl/install"
EMP_DIR="$PWD/src/utils/emp-tool/install"
cmake -S src/utils/mcl -B src/utils/mcl/build -DCMAKE_INSTALL_PREFIX="$MCL_DIR"
cmake --build src/utils/mcl/build -j2
cmake --install src/utils/mcl/build
cmake -S src/utils/emp-tool -B src/utils/emp-tool/build \
  -DCMAKE_INSTALL_PREFIX="$EMP_DIR" -DCRYPTO_IN_CIRCUIT=OFF
cmake --build src/utils/emp-tool/build --target emp-tool -j2
cmake --install src/utils/emp-tool/build
```

## Phoenix

Run from the repository root with GCC, Python and Cargo available. The build installs pinned libsodium and Semi2k if missing, tests ARE, the shuffler and TFHE, and generates or reuses synthetic fixtures in `benchmark-inputs/shepherd-v1`. Use a shared checkout for every node. The archived results contain the releases. A new sweep samples fresh data and noise when fixtures are absent, so the release values and timings can change.

```bash
module load gcc/12.3.0 anaconda3/2023.03
bash scripts/phoenix.sh build
bash scripts/phoenix.sh preview
bash scripts/phoenix.sh are
bash scripts/phoenix.sh mpc
bash scripts/phoenix.sh fhe
```

Preview asks Slurm for estimates without submitting. The three submission commands request 32 paired ARE jobs with shuffle measurements, 4 MPC array tasks and 8 TFHE jobs on account `gts-vzikas3`. Run each once. All three protocols use Gaussian sum, 8-way selection, distinct byte presence and LCB with dimension 2 at 8 through 1024 clients, powers of two. The sweep uses one shared draw per case.

## Collect a new sweep

For a new sweep, enter the smallest actual job ID. The collector reads the newest attempt per case into a fresh directory. A full sweep has 64 ARE online rows, 64 MPC runs and 32 TFHE runs.

```bash
read -r -p "First submitted job ID? " first
out=$(mktemp -d) &&
  python3 scripts/collect_results.py --first-job "$first" --out "$out/outputs/merged" &&
  python3 -B scripts/verify_paper.py --fresh "$out/outputs/merged" &&
  tar -czf phoenix-results.tar.gz -C "$out" outputs/merged
```

The `--fresh` check verifies internal consistency and prints new values without comparing them with the paper's timings. Extract the archive into a separate checkout to plot the new sweep while preserving the original results.
