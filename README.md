# Balanced ARE Protocol

This repository implements the Balanced ARE garbled-circuit protocol in C++. The standalone implementation runs the protocol in one process. The network implementation runs one TCP client per data holder, a shuffler that mixes encrypted shares, and an evaluator that decodes the result and records timing and communication costs.

## Repository layout

| Path | Contents |
| --- | --- |
| `src/are-protocol/` | Shared circuit builders (`circuits/`), OT and Permute-XOR primitives (`ot/`), standalone driver, benchmark, three OT tests (`test/`), and comparison notebook |
| `src/are-protocol-network/` | Evaluator, client, lookup-table generator, partitioning and serialization code, circuit statistics, benchmark scripts, SLURM job, and network visualization notebook |
| `src/are-protocol-network/benchmark/` | Recorded per-client measurements in `merged_csv_final.csv` and six experimental figures |
| `src/utils/{mcl,emp-tool}/` | Local dependency checkouts and installation prefixes created during setup |
| `requirements.txt` | Python dependencies for notebook analysis and visualization |

## Build on Linux x86-64

Use a C++17 compiler with OpenMP, GNU Make, CMake, development headers and libraries for OpenSSL 1.1.1 or newer, libsodium development files and pkg-config, and a CPU with AES, PCLMUL and SSSE3 support. The commands below use GCC 12.3, Herumi mcl v3.08 and EMP-tool 0.3.0. Start at the repository root. On a machine with existing installations, set `MCL_DIR` and `EMP_DIR` to their absolute install prefixes and skip the dependency builds.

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

The network Makefile also declares tests for input shares, selection and circuit statistics. Run `make -C src/are-protocol-network bin/test_selection` with the same build options as above, then run `src/are-protocol-network/bin/test_selection`. The aggregate `make test` target also references `test_input_shares.cpp` and `test_circuit_stats.cpp`, which are absent from this checkout. The setup program can exercise circuit generation and statistics directly, including a per-gate dump. From `src/are-protocol-network/`:

```bash
out=$(mktemp -d)
./bin/setup --circuit-stats --circuit lcb --clients 2 --K 2 --D 2 --NB 2 \
  --csv "$out/stats.csv" --dump-gates "$out/gates.csv"
```

For the definitions of gate, wire and fan-out counts, see [CIRCUIT_STATS.md](src/are-protocol-network/CIRCUIT_STATS.md).

## Benchmarks

### Shared inputs for ARE, MPC and FHE

Generate one private fixture per workload, size and repetition. Each file stores the synthetic client rows, sampled noise, designated noise owner and expected release. Selection uses biased Gumbel codes and distinct counting uses signed Laplace codes. Gaussian sum uses ARE’s calibrated discrete Gaussian sampler. LCB uses one rounded, clipped Laplace draw of scale `ln(N)` per Fenwick node and coordinate, with one round per client. ARE and MPC accept all four workloads. The current FHE runner accepts selection and distinct. Use the same files across backends and match results by `fixture_id`.

```bash
repo="$PWD"
fixtures="$repo/benchmark-inputs/shepherd-v1"
python3 scripts/comparison_fixtures.py --reuse --out "$fixtures" \
    --clients 8 16 32 64 128 --candidates 8 --repetitions 3

cd "$repo/src/mpc-baseline"
sbatch -A ACCOUNT --array=0-3 exp.slurm "$PWD/.local/mp-spdz-0.4.4" "$fixtures"

cd "$repo/src/are-protocol-network"
mkdir -p logs
cases=()
for n in 8 16 32 64; do
    cases+=("$fixtures"/selection-n"$n"-d8-r*.txt "$fixtures"/distinct-n"$n"-r*.txt)
done
port=24000
for fixture in "${cases[@]}"; do
    sbatch -A ACCOUNT --cpus-per-task=12 exp.slurm --fixture "$fixture" min_max_in "$port"
    port=$((port + 256))
done

cd "$repo/src/fhe-baseline"
mkdir -p benchmark/phoenix
fhe_output=$(mktemp -d "$PWD/benchmark/phoenix/shared.XXXXXX")
RAYON_NUM_THREADS=12 srun --cpus-per-task=12 --cpu-bind=threads "$CARGO_TARGET_DIR/release/fhe-baseline" \
    "$fhe_output/csv" fixtures "${cases[@]}"
```

Run these commands after building ARE and FHE and installing MP-SPDZ. Each ARE job on this grid needs up to 129 consecutive ports. Run FHE from a 12-core CPU allocation. Use the same CPU budget and node type for reported runs. Report per-client computation, total upload bytes, post-submission work and communication, and setup/preprocessing. Label each harness's wall-clock interval. ARE starts from a synchronized client release and uses TCP. MPC's `release_to_exit_s` starts at the holder gate and includes staging, cold server startup and live preprocessing on loopback. FHE's `online_s` measures serial local uploads, evaluation and decryption, with serialized payload bytes and no network transport. Its `eval_s` and `decrypt_s` show the post-upload computation and release separately.

The ARE command defaults to two shuffled shares per contributor for cost and correctness tests. A two-contributor tag then contains four records with only six candidate subsets for either contributor. A statistically private paper configuration needs a share count derived for the actual record format, contributor count and number of tags in the evaluated circuit. The MPC share count has a different meaning. It uses one share per server and relies on the two servers being independently trusted to avoid collusion.

Treat the fixtures as private benchmark data. The trusted harness sees the plaintext fixture. The designated holder supplies its noise through ARE input wires, MPC shares, or FHE ciphertexts. Sampling happens before timing and fresh protocol randomness is used for each run. These fixtures measure secure evaluation with controlled inputs. A DP deployment needs appropriate fresh noise from a party trusted to keep it secret from the output recipient, and a privacy analysis of the finite-precision mechanism.

### ARE network benchmarks

Run the network commands from `src/are-protocol-network/`. For repeated benchmarks, `./bin/gen_tables .` precomputes the 12- and 20-bit lookup tables in `bin/`. The mmap files let client processes share the tables. A small end-to-end run uses one evaluator and two local clients:

```bash
out=$(mktemp -d)
printf '0 0 1 1\n' > "$out/owners.txt"
OMP_NUM_THREADS=1 python3 run_experiment.py --out benchmark/example --port 12345 -- \
    --circuit seqsum --partition topo_bal --clients 2 --K 2 --input-owners "$out/owners.txt"
```

The local launcher starts the relay and clients with synthetic inputs. Supply `--input-owners` with one client ID per input wire, in circuit order. For a known-answer run with separate processes, use the [Gaussian-sum runner](src/secure-shuffler/README.md#reproduce-the-p3-loopback-integration). Use `--port` to reserve a free range of `2N + 1` ports and `--shares` to set the number of shares per encoding (default `2`). For a benchmark sweep, give `--input-owners` a directory with files named `CIRCUIT-N.txt`. The sweep reads that directory from `INPUT_OWNERS`. The Slurm job takes it as an argument.

Pass `--sample-noise` to `bin/setup` or after `--` in `run_experiment.py` to have a client sample noise locally for `select`, `distinct`, `distincthist`, `lcb`, or `gausssum`. For sweeps and Slurm jobs, set `ARE_SAMPLE_NOISE=1`. Assign every noise wire to the same client in `--input-owners`. Leave the public constant wire of `distincthist` or `gausssum` in the ownership map. Each input file contains only the client's data bits, in wire order. Clients sample before the benchmark's online timer starts. The sampling client must keep the noise private from the evaluator.

- `bash run_benchmarks.sh CIRCUIT MODE N_MIN N_MAX BASE_PORT` sweeps powers of two and writes `benchmark/csv/audit_<circuit>_<mode>.csv`. Repeating a pair reuses that filename. Each sweep also saves the online summary in its run directory.
- On Phoenix, each `sbatch -A ACCOUNT exp.slurm CIRCUIT CLIENTS GATE_PARTITION OWNERS_DIR BASE_PORT` submits one circuit and client count. Run `mkdir -p logs` before submitting. Generate the public owner files with `python3 generate_input_owners.py --out owners --clients 8 16 --noise-owner ID`, using an explicit client ID for synthetic noise input. Use matching `K`, `D` and `NB` settings in generation and submission. Each job writes a separate directory under `benchmark/phoenix/` with the Slurm job ID in its name.
- Setup also supports `seqsum`, `treesum`, `treemech`, `bitonic` and `distincthist`. Partition choices are `topo_bal`, `unbal`, `nonxor_bal`, `min_cut` and `min_max_in`. Use `--K`, `--D`, `--T` and `--NB` to set the circuit parameters.

`setup.csv` measures circuit generation, ownership and partition preparation, evaluator key generation, and setup file writes for a fresh configuration. Run-time role startup, lookup table generation, and synthetic input generation are outside that measurement. Distribute only `setup/public/` to clients and keep `setup/private/` with the evaluator. The relay needs only the client count and socket configuration.

`online.csv` measures from client encoding through decoding the final output. It contains evaluator and relay computation times and application bytes over each of the three paths. `clients.csv` gives the per-client computation and bytes. Each path's byte count includes application framing.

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
