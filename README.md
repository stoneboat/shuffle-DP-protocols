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

Use a C++17 compiler with OpenMP, GNU Make, CMake, development headers and libraries for OpenSSL 1.1.1 or newer, libsodium 1.0.19 or newer with development files and pkg-config, and a CPU with AES, PCLMUL and SSSE3 support. The commands below use GCC 12.3, Herumi mcl v3.08 and EMP-tool 0.3.0. Start at the repository root. On a machine with existing installations, set `MCL_DIR` and `EMP_DIR` to their absolute install prefixes and skip the dependency builds.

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

The ARE network Makefile can reuse libsodium 1.0.20 from the documented MP-SPDZ source build. If Phoenix only provides 1.0.18 and the MPC install is unavailable, install the same pinned release once from the repository root. For another existing install, pass its absolute path as `SODIUM_PREFIX` to make.

```bash
bash scripts/install_libsodium.sh "$PWD/src/utils/libsodium/install"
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

Run the network circuit tests with `make -C src/are-protocol-network test` using the same build options as above. Run the Python noise and fixture tests with `python3 -m unittest discover -s tests`. The setup program can exercise circuit generation and statistics directly, including a per-gate dump. From `src/are-protocol-network/`:

```bash
out=$(mktemp -d)
./bin/setup --circuit-stats --circuit lcb --clients 2 --K 2 --D 2 --NB 2 \
  --csv "$out/stats.csv" --dump-gates "$out/gates.csv"
```

For the definitions of gate, wire and fan-out counts, see [CIRCUIT_STATS.md](src/are-protocol-network/CIRCUIT_STATS.md).

## Benchmarks

### Shared inputs for ARE, MPC and FHE

Generate one private fixture per workload, size and repetition. Each file stores the synthetic client rows, sampled noise, designated noise owner for single-holder backends and expected release. Selection uses biased Gumbel codes and distinct counting uses signed Laplace codes. Gaussian sum uses ARE’s calibrated discrete Gaussian sampler. LCB uses one independent discrete Laplace draw per Fenwick node and coordinate, with one round per client. New LCB fixtures record the release width in the header and use `-discrete-v3-` in the filename. The readers also accept older discrete and clipped fixtures. ARE, MPC and TFHE accept all four shared workloads. The TFHE fixture runner evaluates both bitonic sort and byte presence for distinct count by default. Use the same files across backends and match results by `fixture_id` and, for distinct, `distinct_circuit`. The TFHE build, per-holder measurements and single-job Phoenix command are in the [FHE baseline guide](src/fhe-baseline/README.md).

The Python samplers live in [fixtures/noise.py](scripts/fixtures/noise.py), and the fixture reader and generator live in [fixtures/comparison.py](scripts/fixtures/comparison.py). Live MPC holders call the same Python LCB sampler with private randomness. ARE uses the C++ samplers in [noise.h](src/are-protocol/noise.h). Its network client encodes the draws it owns in [client_noise.h](src/are-protocol-network/client_noise.h).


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
    if [[ ${fixture##*/} == distinct-* ]]; then
        for method in bitonic_sort byte_presence; do
            sbatch -A ACCOUNT --cpus-per-task=12 exp.slurm --fixture "$fixture" min_max_in "$port" "$method"
            port=$((port + 256))
        done
    else
        sbatch -A ACCOUNT --cpus-per-task=12 exp.slurm --fixture "$fixture" min_max_in "$port"
        port=$((port + 256))
    fi
done

cd "$repo/src/fhe-baseline"
mkdir -p benchmark/phoenix
fhe_output=$(mktemp -d "$PWD/benchmark/phoenix/shared.XXXXXX")
RAYON_NUM_THREADS=12 srun --partition=cpu-large --nodes=1 --ntasks=1 --cpus-per-task=12 --mem=100G \
    --cpu-bind=threads "$CARGO_TARGET_DIR/release/fhe-baseline" \
    "$fhe_output/csv" fixtures "${cases[@]}"
```

Run these commands after building ARE and FHE and installing MP-SPDZ. Each ARE job on this grid needs up to 129 consecutive ports. The shuffler keeps its complete ciphertext batch in RAM. For 1,024-client LCB with one node per client, eight-bit inputs, dimension two, 184 shares and `min_max_in`, the setup implies 8,531,040,768 shuffled records of 90 bytes each with AEGIS-128L (715.06 GiB of ciphertext). Allocator overhead, vector capacity and the other processes increase peak memory. That case needs a node with more host memory than the example requests. Peak memory and runtime require a cluster measurement. The ARE batch script uses Slurm’s wall time. Local runs default to 7,200 seconds. All three comparison commands request one node, one task, 12 CPUs and 100 GiB of memory. When running FHE inside an existing allocation, request the same resources when creating the allocation. Build on that node if the binary is in node-local storage. Record the assigned partition and CPU model for each reported run.

Report per-client computation, total upload bytes, post-submission work and communication, and setup/preprocessing. Label each harness's wall-clock interval. ARE starts from a synchronized client release and uses TCP. MPC's `release_to_exit_s` starts at the holder gate and includes staging, cold server startup and live preprocessing on loopback. FHE's `online_s` measures serial local uploads, evaluation and decryption, with serialized payload bytes and no network transport. Its `eval_s` and `decrypt_s` show the post-upload computation and release separately.

ARE sends each masked BN254 triple directly to the evaluator and sends fresh scalar shares of its three independent masks through the shuffler. The default `--shares 184` is the number of shares **per mask, per contributor**. Each input encoding pair therefore produces 1,104 shuffled records per contributor. A boundary pair adds 184 independent XOR shares for its boundary mask, giving 1,288 records. Each pair also sends 960 masked bytes directly. Use `SHARES=2` only for small correctness runs. The 184-share setting covers a per-run statistical distance of at most 2⁻⁴⁰ for masked aggregation on the four evaluated circuits at powers of two from 8 to 1,024 clients, with eight selection candidates, LCB dimension two, eight-bit inputs, per-round LCB noise ownership and noise owner zero for the other workloads. This calculation assumes honest parties, fresh independent masks and shares, and an ideal unlinkable shuffle. It counts all two-contributor scalar and boundary XOR lists in each partition. For an input encoded entirely by one client, the evaluator recovers that client's combined encoding. The MPC comparison uses one additive share per server.

For the paper's distinct-count comparison, network ARE defaults to the original bitonic sorting circuit at every supported client count. Standalone ARE gives each client `K` unsigned data bits, representing values from 0 through `2^K - 1`. The shared distinct fixtures fix `K=8` for ARE, MPC and FHE, matching the archived network sweep from 8 to 1,024 clients. With this domain the true count is at most `min(N, 256)` before noise. The fixture generator's `--bit-width` option applies only to Gaussian sum and LCB. The historical standalone ARE experiment 20 used four data bits and eight noise bits.

Setup builds the circuit before assigning gates to clients. At a given size, use the same fixture, share count and circuit in both partitions. To pin sorting explicitly for a shared-fixture sweep, set `ARE_DISTINCT_METHOD=bitonic_sort`. Check the `distinct_circuit` column of each run's `online.csv`, including previously generated results.

The optional ARE `byte_presence` circuit checks which of the 256 possible eight-bit values occur and releases the same noisy count. Each of the MPC and TFHE distinct benchmarks runs both `bitonic_sort` and `byte_presence` for each fixture and records the method in `distinct_circuit`. It is available through an explicit `--distinct-method` in setup or `--fixture-distinct-method` in the fixture runner. At 1,024 clients, eight-bit inputs, 184 shares and `min_max_in`, the estimated common-key ciphertext payload is 1,655.92 GiB for bitonic and 306.63 GiB for byte presence. These sizes exclude framing and allocator overhead. The current shuffler retains the entire batch in memory.

For LCB, both network ARE partitions use the same Fenwick tree and the same raw signed node draws. With one round per client, client `t` supplies its data and its node noise for each of the `d + d²` coordinates. At 1,024 rounds, dimension two and eight data bits, every client has 48 data wires and 132 noise wires (six 22-bit words). The circuit computes each interval sum and adds that node’s noise. To release prefix `t`, the evaluator adds the noisy node to the prefix at `t & (t-1)`, starting from prefix zero. Each noisy node is also the difference of those two released prefixes. This equivalence assumes that the evaluator may see the complete prefix sequence. A client that sees the releases and knows its node noise can recover that node’s exact interval sum. The usual comparison assumes private noise and an evaluator that does not collude with its holders.

The privacy unit is one replaced client row. The fixture domain allows each of its `C = d + d²` coordinates to vary independently from zero to `U = 2^K − 1`. One replacement changes at most `h = floor(log2 T) + 1` Fenwick nodes. Replacing the first row of zeros by a row of all `U` attains the joint L1 sensitivity `b = h C U`. Both backends use discrete Laplace scale `b` for the paper's ε = 1. With 1,024 rounds, dimension two and byte data, `b = 16,830`. Tighter assumptions on actual feature and reward contributions would need their own sensitivity calculation.

Each client samples with private random bits and integer arithmetic. Both backends release signed prefixes modulo the same public power of two. Reduction modulo that power is post-processing of the full noisy tree, so a final clamp is unnecessary. Width controls accuracy. For one discrete Laplace draw `Z`, `E[exp(±Z/(2b))] ≤ 4/3`. A prefix uses at most `h` independent draws. A two-sided exponential tail bound and a union bound over the `TC` released coordinates give a probability below 2⁻⁴⁰ that any prefix wraps when the signed range includes `TU + ceil(2b × (7(41 + bit_length(TC)) + 3h) / 10)`. This uses the upper bounds `ln(2) < 0.7` and `ln(4/3) < 0.3` and gives 22 bits for the 1,024-round example. The sampler keeps the low bits of every draw, including the tails. [Integer sampler, Algorithm 2](https://papers.nips.cc/paper/2020/file/b53b3a3d6ab90ce0268229151c9bde11-Supplemental.pdf)

Fresh network setups use `fenwick_nodes` for input widths of 1–30 bits. The `lcb_circuit` field in `online.csv` identifies this circuit and the older `noisy_increments` and `fenwick` circuits when replaying saved setups. Use the ownership map generated for the new run. Live LCB sampling checks that each round has a different holder and that the holder owns all its data and node noise. For a partition comparison, report the maximum per-client compute time and wire upload alongside the median, using the same fixture and circuit in both arms. The network `unbal` partition puts the garbling on one client and uses the same masked-share implementation as `min_max_in`.

Treat the fixtures as private benchmark data. The trusted harness sees the synthetic rows and node draws. ARE, MPC and TFHE distribute the same saved LCB draws by round for comparisons. Live ARE and standalone MPC sample on each holder before submission. The analyzer must have no access to private draws, seeds, or fixture files. MPC assumes two non-colluding servers. For other workloads, the designated holder supplies the noise through the corresponding ARE input wires, MPC shares or FHE ciphertexts. Sampling precedes timing and each run uses fresh protocol randomness. A deployment needs a privacy analysis for its finite-precision mechanism and the information visible to each party.

### ARE network benchmarks

Run the network commands from `src/are-protocol-network/`. For repeated benchmarks, `./bin/gen_tables .` precomputes the 12- and 20-bit lookup tables in `bin/`. The mmap files let client processes share the tables. A small end-to-end run uses one evaluator and two local clients:

```bash
out=$(mktemp -d)
printf '0 0 1 1\n' > "$out/owners.txt"
OMP_NUM_THREADS=1 python3 run_experiment.py --out benchmark/example --port 12345 -- \
    --circuit seqsum --partition topo_bal --clients 2 --K 2 --input-owners "$out/owners.txt"
```

The local launcher starts the shuffler and clients with synthetic inputs. Supply `--input-owners` with one client ID per input wire, in circuit order. For a known-answer run with separate processes, use the [Gaussian-sum runner](src/secure-shuffler/README.md#reproduce-the-p3-loopback-integration). Use `--port` to reserve a free range of `2N + 1` ports and `--shares` to set the number of shares per mask (default `184`). For a benchmark sweep, give `--input-owners` a directory with files named `CIRCUIT-N.txt`. The sweep reads that directory from `INPUT_OWNERS`. The Slurm job takes it as an argument.

Pass `--sample-noise` to `bin/setup` or after `--` in `run_experiment.py` to have a client sample noise locally for `select`, `distinct`, `distincthist`, `lcb`, or `gausssum`. For sweeps and Slurm jobs, set `ARE_SAMPLE_NOISE=1`. Fresh LCB setups sample privately by default. Use `--supplied-lcb-noise` for explicit replay inputs that include the noise. For LCB, assign each complete noise word to its round’s client in `--input-owners`. For the other workloads assign all noise wires to one client. Leave the public constant wire of `distincthist` or `gausssum` in the ownership map. Each input file contains only the client's data bits, in wire order. Clients sample before the benchmark's online timer starts. The sampling client must keep the noise private from the evaluator.

- `bash run_benchmarks.sh CIRCUIT MODE N_MIN N_MAX BASE_PORT` sweeps powers of two and writes `benchmark/csv/audit_<circuit>_<mode>.csv`. Repeating a pair reuses that filename. Each sweep also saves the online summary in its run directory.
- On Phoenix, each `sbatch -A ACCOUNT exp.slurm CIRCUIT CLIENTS GATE_PARTITION OWNERS_DIR BASE_PORT` submits one circuit and client count. Run `mkdir -p logs` before submitting. Generate the public owner files with `python3 generate_input_owners.py --out owners --clients 8 16 --noise-owner ID`, using an explicit client ID for synthetic noise input. Use matching `K`, `D` and `NB` settings in generation and submission. Each job writes a separate directory under `benchmark/phoenix/` with the Slurm job ID in its name.
- After building the network binaries and lookup tables, `python3 submit_comparison.py` submits five workload variants at each power of two from 8 to 1,024 clients. The launcher uses the `gts-vzikas3` account and `inferno` QoS by default. Each sweep job requests one node, 24 CPUs and 48 hours for both runs together. It requests `cpu-large` with 400 GiB through 128 clients and 740 GiB above that. Three jobs request one A100 for access to a node with more host RAM. Bitonic at 512 and LCB at 1,024 request 1,500 GiB. Bitonic at 1,024 requests 1,980 GiB. ARE runs on the CPU in all cases. It runs `unbal` followed by `min_max_in` on one fixture and writes each arm separately. Both distinct variants share the same fixture and receive an explicit circuit method. The launcher tracks new LCB jobs separately from historical clipped runs and records 24-CPU jobs in `benchmark/phoenix/five-paired-aegis128l-24cpu.tsv` or `five-paired-sealed-box-24cpu.tsv`. It observes the 50-job limit. Rerun it to submit cases that lacked a slot or were rejected. At 1,024 clients, balanced bitonic may exceed even the larger node’s RAM once the relay’s per-record allocations are included.
- Setup also supports `seqsum`, `treesum`, `treemech`, `bitonic` and `distincthist`. Partition choices are `topo_bal`, `unbal`, `nonxor_bal`, `min_cut` and `min_max_in`. Use `--K`, `--D`, `--T` and `--NB` to set the circuit parameters.

Fresh network ARE runs use `common-key` share encryption. The trusted launcher generates one random 32-byte key for each online run, including when reusing `--setup-dir`. It supplies the key through a separate stdin pipe to each client and the evaluator. The shuffler receives only the client count and port. Fresh setups always record `aegis-128l` in `public/share-cipher.txt`. Both arms use the first 16 bytes of their fresh session key for AEGIS-128L. Each 42-byte share uses a fresh random 16-byte nonce and a 32-byte tag, giving 90 bytes before framing. The largest fixture sends about 20 billion records under one fresh key, below libsodium’s limit of 2⁴⁸ records for random nonces. Older setups use their recorded cipher, or XChaCha20-Poly1305 when the cipher file is absent. [Libsodium AEGIS-128L](https://doc.libsodium.org/secret-key_cryptography/aead/aegis-128l)

For timing comparisons, `clients.csv` gives `are_s` for timed client work including garbling, encoding, masking and share generation, and `encrypt_s` for batch encryption including nonce generation. Their sum is the `client_compute_s` column. The network client excludes socket writes from its phase timers and `total_time_us` in new runs. Earlier raw `total_time_us` values included writes. `client_online_s` runs from the common release through the final socket flush and includes time spent waiting to upload. The share timer in `share_time_us` is already included in the client phase timers. `online.csv` gives `online_wall_seconds` from that same release through the evaluator’s final decoded output. The setup timer is separate. Relay ingress measures enqueue work, and relay forwarding includes blocked sends and the final flush.

Each client process creates shares in order and encrypts independent records in bounded batches. The evaluator authenticates and decrypts batches in parallel, then aggregates the shares by tag. It unmasks and decodes the 16 independent bytes of each wire label in parallel. Gate evaluation follows circuit order. Under Slurm, the launcher divides available client cores across all clients, reserving two for the relay and evaluator. Each client gets at least one thread. Once the client submissions have been read, decryption can use all but one of the allocated CPUs. With 24 CPUs and eight clients, each client uses two threads. The relay and evaluator can each use up to 23 workers during their successive shuffle and decryption stages. Outside Slurm, OpenMP follows `OMP_NUM_THREADS`. Both CSVs record the configured worker counts.

All key holders can decrypt or create records. This mode assumes honest clients and a shuffler that keeps its ingress data separate from the analyzer. The single-user loopback benchmark trusts the host. On separate hosts, a trusted setup must deliver the same fresh key privately and authentically to each client and the evaluator. Their native binaries accept `--session-key-file PATH` for a protected 32-byte binary file or `--session-key-file -` for a private pipe.

Use `--share-encryption sealed-box` in the runner or `ARE_SHARE_ENCRYPTION=sealed-box` for Slurm to compare the previous encryption on fresh setups. Saved setups containing the original evaluator public key use sealed boxes. In that mode clients receive the authentic public key and the evaluator keeps `setup/private/`. Check `share_encryption` in each new `online.csv`.

`setup.csv` times circuit generation, ownership and partition preparation, setup file writes, and sealed-box key generation when selected. The common session key is generated and delivered at role startup, before the online timer.

`online.csv` measures from client encoding through decoding the final output. It contains evaluator and shuffler computation times and application bytes over each of the three paths. `clients.csv` gives the per-client computation and bytes. Each path's byte count includes application framing.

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
