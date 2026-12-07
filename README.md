# Balanced ARE Protocol

This repository implements the Balanced ARE garbled-circuit protocol in C++. The standalone implementation runs the protocol in one process. The network implementation runs one TCP client per data holder and an evaluator that builds and partitions the circuit, coordinates the clients, and records timing and communication costs.

## Repository layout

| Path | Contents |
| --- | --- |
| `src/are-protocol/` | Shared circuit builders (`circuits/`), OT and Permute-XOR primitives (`ot/`), standalone driver, benchmark, three OT tests (`test/`), and comparison notebook |
| `src/are-protocol-network/` | Evaluator, client, lookup-table generator, partitioning and serialization code, circuit statistics, benchmark scripts, SLURM job, and network visualization notebook |
| `src/are-protocol-network/benchmark/` | Recorded per-client measurements in `merged_csv_final.csv` and six experimental figures |
| `src/utils/{mcl,emp-tool}/` | Local dependency checkouts and installation prefixes created during setup |
| `requirements.txt` | Python dependencies for notebook analysis and visualization |

## Build on Linux x86-64

Use a C++17 compiler with OpenMP, GNU Make, CMake, OpenSSL development headers and libraries, and a CPU with AES, PCLMUL and SSSE3 support. The commands below use GCC 12.3, Herumi mcl v3.08 and EMP-tool 0.3.0. Start at the repository root. On a machine with existing installations, set `MCL_DIR` and `EMP_DIR` to their absolute install prefixes and skip the dependency builds.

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

Both Makefiles use the installed headers and `lib/` directories. The standalone build needs SSSE3 for EMP intrinsics and takes an OpenSSL prefix (`/usr` on the verification host).

```bash
make -C src/are-protocol -j2 CXX='g++ -mssse3' SSL_DIR=/usr MCL_DIR="$MCL_DIR" EMP_DIR="$EMP_DIR"
make -C src/are-protocol-network -j2 MCL_DIR="$MCL_DIR" EMP_DIR="$EMP_DIR"
```

## Tests and circuit statistics

From the repository root, run the three standalone tests. Check the printed `YES` results for Rabin-OT and both String OT choices. Permute-XOR checks both choices and returns a failing exit status on a mismatch.

```bash
src/are-protocol/bin/rabin_ot_are
src/are-protocol/bin/string_ot_are
src/are-protocol/bin/permxor_are
```

The network Makefile also declares `make test` for input shares, selection and circuit statistics. The merged branch lacks `test_input_shares.cpp`, `test_selection.cpp` and `test_circuit_stats.cpp`, so that target cannot run from this checkout. The evaluator can exercise circuit generation and statistics directly, including a per-gate dump. From `src/are-protocol-network/`:

```bash
out=$(mktemp -d)
./bin/evaluator --circuit-stats --circuit lcb --clients 2 --K 2 --D 2 --NB 2 \
  --csv "$out/stats.csv" --dump-gates "$out/gates.csv"
```

For the definitions of gate, wire and fan-out counts, see [CIRCUIT_STATS.md](src/are-protocol-network/CIRCUIT_STATS.md).

## Benchmarks

Run the network commands from `src/are-protocol-network/`. For repeated benchmarks, `./bin/gen_tables .` precomputes the 12- and 20-bit lookup tables in `bin/`. The mmap files let client processes share the tables. A small end-to-end run uses one evaluator and two local clients:

```bash
out=$(mktemp -d)
OMP_NUM_THREADS=1 ./bin/evaluator --benchmark --circuit seqsum --partition unbal \
  --n-min 2 --n-max 2 --K 2 --port 20500 --csv "$out/network.csv"
```

A completed two-client smoke run writes two data rows to the CSV. The network evaluator sets `correct=1` on completion. To check decoded values independently, run `seqsum` with two clients, `--K 2` and `--partition topo_bal`, and supply `--input 10` to client 0 and `--input 01` to client 1. In least-significant-bit-first order the expected evaluator output is `110` (1 + 2 = 3). To run a single configuration directly, use `./bin/evaluator --spawn-clients --clients N --circuit CIRCUIT --partition MODE`. Use `--port` to select a free base port and `--shares` to set the number of shares per encoding (default `2`).

- `bash run_benchmarks.sh CIRCUIT MODE N_MIN N_MAX BASE_PORT` sweeps powers of two and writes `benchmark/csv/audit_<circuit>_<mode>.csv`. Repeating a pair reuses that filename. Pass a fresh `--csv` path to the evaluator to keep runs separate.
- `exp.slurm` runs a 16-task array across `gausssum`, `select`, `distinct` and `lcb` and four partition modes. Check the site-specific account and partition, then run `mkdir -p logs` and `sbatch exp.slurm` from the network directory. Results go under `benchmark/csv_shares_${SHARES}/`, with `SHARES` defaulting to `2`.
- The evaluator also supports `seqsum`, `treesum`, `treemech`, `bitonic` and `distincthist`. Partition choices are `topo_bal`, `unbal`, `nonxor_bal`, `min_cut` and `min_max_in`. Use `--K`, `--D`, `--T` and `--NB` to set the circuit parameters.

For standalone measurements, the positional arguments are the output CSV and experiment-set number. For example, from `src/are-protocol/`, `./bin/benchmark "$(mktemp -d)/and-chain.csv" 1` runs the balanced and unbalanced AND-chain cases. The standalone process also looks for lookup tables in its working directory's `bin/`. To precompute them there, run `../are-protocol-network/bin/gen_tables .` from the standalone directory.

## Visualize recorded results

On PACE, run this setup script from the repository root:

```bash
bash scripts/local/install_python_pace.sh
```

The script creates the environment and notebook caches under `/tmp/python-venv/shuffle-dp-are` using packages from PACE's `anaconda3/2023.03` module. It stores only the kernel registration in your home directory. Select **Python (Shuffle DP ARE)** in Jupyter or `/tmp/python-venv/shuffle-dp-are/bin/python` in VS Code.

PACE's `/tmp` is local to each node. Run the setup from a terminal on the node where your notebook will run, such as the terminal in your PACE Jupyter session. Rerun it after changing nodes or after scratch storage is cleared.

On other systems, install the analysis packages with `python -m pip install -r requirements.txt` in your Python environment and select that environment in Jupyter.

`visualize_network.ipynb` reads the bundled CSV and writes six PNGs under `benchmark/`. To reproduce the plots while preserving the recorded figures, open the notebook in a scratch copy:

```bash
plots=$(mktemp -d)
mkdir "$plots/benchmark"
cp src/are-protocol-network/visualize_network.ipynb "$plots/"
cp src/are-protocol-network/benchmark/merged_csv_final.csv "$plots/benchmark/"
cd "$plots"
module load anaconda3/2023.03  # PACE
export JUPYTER_RUNTIME_DIR=/tmp/python-venv/shuffle-dp-are/runtime  # PACE
jupyter lab visualize_network.ipynb
```

Outside PACE, install `jupyterlab` if your environment needs that frontend. The standalone `visualize_comparison.ipynb` retains its saved plots. Re-executing it requires `comparison_results.csv` and `lcb_all_results.csv` alongside the notebook. Those two inputs are external to this checkout.
