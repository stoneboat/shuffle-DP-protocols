# Balanced ARE for shuffle differential privacy

Clients garble circuit partitions and send masked encodings to an evaluator. A separate shuffler mixes encrypted mask shares. The evaluator combines both uploads and releases the noisy answer. The benchmark assumes honest clients and a shuffler that does not collude with the evaluator.

[Network ARE](src/are-protocol-network) · [Shuffler](src/secure-shuffler) · [Semi2k](src/mpc-baseline) · [TFHE](src/fhe-baseline) · [Paper checks and limitations](SHEPHERD_CODE_REVIEW.md)

## First build on Linux x86-64

Use GCC 12 with OpenMP, CMake, Make, OpenSSL development headers, pkg-config, Python 3.9+, Rust 1.91.1 and Cargo. Skip these two dependencies if already installed at the paths below.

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

Run from the repository root with GCC, Python and Cargo available. The build installs pinned libsodium and Semi2k if missing, tests ARE, the shuffler and TFHE, and reuses matching synthetic fixtures in `benchmark-inputs/shepherd-v1`. Use a shared checkout for every node.

```bash
module load gcc/12.3.0 anaconda3/2023.03
bash scripts/phoenix.sh build
bash scripts/phoenix.sh preview
bash scripts/phoenix.sh are
bash scripts/phoenix.sh mpc
bash scripts/phoenix.sh fhe
```

Preview asks Slurm for estimates without submitting. The three submission commands request 32 paired ARE jobs with shuffle measurements, 4 MPC array tasks and 8 TFHE jobs on account `gts-vzikas3`. Run each once. All three protocols use Gaussian sum, 8-way selection, distinct byte presence and LCB with dimension 2 at 8 through 1024 clients, powers of two. The sweep uses one shared draw per case. Use `python3 -B -m unittest discover -s tests` for the Python tests.

## Collect and plot

The latest [merged results](outputs/merged) are included. Install `requirements.txt` and run [visualize_network.ipynb](src/are-protocol-network/visualize_network.ipynb). Figure 4 can be generated independently with `python3 src/are-protocol-network/figure4.py`.

For a new sweep, enter the smallest actual job ID. The collector reads the newest attempt per case into a fresh directory. A full sweep has 64 ARE online rows, 64 MPC runs and 32 TFHE runs.

```bash
read -r -p "First submitted job ID? " first
out=$(mktemp -d) &&
  python3 scripts/collect_results.py --first-job "$first" --out "$out/outputs/merged" &&
  tar -czf phoenix-results.tar.gz -C "$out" outputs/merged
```

Check the counts before extracting the archive at the repository root to replace the previous results.
