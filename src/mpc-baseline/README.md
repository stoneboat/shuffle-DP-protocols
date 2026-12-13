# Outsourced secret-sharing MPC baseline

Two MP-SPDZ Semi2k servers evaluate selection, distinct counting, Gaussian sum, or linear contextual bandit statistics after the data holders have disconnected. Every holder sends one additive share to each server in a single application round. The package contains the programs, external input adapters, correctness oracles and PACE preflight measurements for selection and distinct counting. [Preflight results and assessment](PREFLIGHT.md)

## Reproduce the measurements

Run the following in `src/mpc-baseline`. The measured build is the official MP-SPDZ v0.4.4 Linux-adx release. The installer checks the archive and VM SHA-256 digests and retains the compiler, licenses and Semi2k VM. It needs x86-64 Linux with AES, AVX2, BMI2 and ADX. The runner uses Python 3.9+, OpenSSL, GNU time and two local TCP listeners. On this PACE allocation the MPC experiment used cores 12–23. Substitute an assigned CPU set of at most 12 cores on other hosts. [Pinned release](https://github.com/data61/MP-SPDZ/releases/tag/v0.4.4)

```bash
scripts/install_mpspdz.sh .local/mp-spdz-0.4.4
mpc_release="$PWD/.local/mp-spdz-0.4.4"
python3 programs/reference.py
taskset -c 12-17 python3 scripts/benchmark.py --mp-spdz "$mpc_release" \
    --clients 4 8 16 32 --candidates 4 8 --repetitions 3 --output runs/direct
taskset -c 12-17 python3 scripts/benchmark.py --mp-spdz "$mpc_release" \
    --clients 4 8 16 32 --candidates 4 8 --repetitions 3 --ready-clients --output runs/ready
taskset -c 16-17 python3 scripts/measure_traffic.py --mp-spdz "$mpc_release" \
    --output runs/transport.csv
```

Choose fresh output paths when repeating the commands. The benchmark compiles the selected `.mpc` files with `-R 64` in a temporary workspace and checks every release against Python. Each trial has fresh shares, disjoint server working directories and fresh preprocessing. Certificates and bytecode are prepared before the timed interval. The two VMs run with `-N 2 -p PARTY -ip HOSTFILE -e -v -b 1000 -IF PRIVATE_PREFIX PROGRAM`. Two servers are the only MPC parties, for all client counts.

### Submit the four MPC workloads on Phoenix

Generate or extend the shared input directory with [the repository comparison commands](../../README.md#shared-inputs-for-are-mpc-and-fhe). From `src/mpc-baseline`, submit all four jobs after installing MP-SPDZ.

```bash
sbatch -A ACCOUNT --array=0-3 exp.slurm "$PWD/.local/mp-spdz-0.4.4" "$fixtures"
```

Array tasks `0` through `3` run selection, distinct counting, Gaussian sum and LCB respectively, on one node per task. Defaults are `8 16 32 64 128` clients, three repetitions, eight selection candidates, eight-bit Gaussian and LCB data, and LCB dimension two. Each LCB holder supplies its own round’s noise. Other fixtures specify a noise owner. Set `MPC_CLIENT_COUNTS`, `MPC_REPETITIONS`, `MPC_SELECTION_CANDIDATES`, `MPC_BIT_WIDTH` and `MPC_LCB_DIMENSION` when using a different grid.

Omitting the fixture directory for `--array=2-3` selects the Gaussian preflight and the LCB run with privately sampled client noise. LCB also runs a separate fixed negative-noise test. `MPC_NOISE_BITS` sets the minimum Gaussian arithmetic width. The shared sampler calibrates noise from the client count and input width.

Each array task writes `runs.csv`, `clients.csv`, and `servers.csv` under `benchmark/phoenix/<array-job-id>/<workload>/`. Set `MPC_OUTPUT_DIR` to change the base directory. `--ready-clients` releases pre-launched holders together. `ready_ingress_s` starts at that release and ends when the private shares have been staged. `release_to_exit_s` continues through both VM exits. The two servers start after staging, so this interval includes VM startup and live preprocessing.

### LAN and WAN latency between Semi2k servers

Pass `--networks lan wan` to `scripts/benchmark.py` or set `MPC_NETWORKS="lan wan"` for Slurm. Each requested profile runs the same circuit and fixture with fresh shares and live preprocessing. The order rotates across repetitions. Use shared fixtures to keep the inputs and noise identical.

| Profile | Target round trip | Inter-server path |
|---|---:|---|
| `local` (default) | Unspecified | Direct loopback, as in the original benchmark |
| `control` | No added delay | Loopback through the proxy |
| `lan` | 0.1 ms | Delayed proxy |
| `wan` | 100 ms | Delayed proxy |

[MD-ML, §6.1](https://www.usenix.org/system/files/usenixsecurity24-yuan.pdf#page=11) and [SMASH, §7.1](https://www.usenix.org/system/files/conference/usenixsecurity26/sec26_prepub_lv.pdf#page=11) use this pair of round-trip times. Their bandwidth settings differ. This experiment isolates latency. It leaves bandwidth uncapped, keeps client uploads local, and delays the two directions of the servers' TCP streams equally, including TLS and live preprocessing. TCP connection establishment remains local. The proxy does not require administrator privileges.

From `src/mpc-baseline` on Phoenix, the following runs both profiles in the same four array tasks. It assumes the shared fixtures and pinned binary are already installed.

```bash
export MPC_NETWORKS="lan wan"
export MPC_CLIENT_COUNTS="8 16 32 64 128 256 512 1024"
export MPC_REPETITIONS=1
sbatch -A gts-vzikas3 -q inferno -p cpu-small -t 01:00:00 --array=0-3 exp.slurm "$PWD/.local/mp-spdz-0.4.4" "$PWD/../../benchmark-inputs/shepherd-v1"
```

Before timing the grid, the runner estimates loopback overhead and checks the median of 11 one-byte echo round trips after warm-up. All three CSVs identify the `network`, `target_rtt_ms`, `proxy_delay_one_way_ms` and measured `echo_rtt_ms`. The echo is an unloaded calibration per profile. Inspect it before reporting results, especially if overhead alone exceeds the LAN target. A warning flags errors above 10%. The WAN trial timeout is 30 minutes per VM pair. The Slurm time limit covers the entire array task.

Group results by network as well as circuit, size and repetition. In `runs.csv`, `vm_s` is the slower VM's internal time including live preprocessing, `online_s` isolates the online phase, and `server_wall_s` includes server startup and exit. Use `release_to_exit_s` for elapsed time from synchronized client release. The proxy counts both directions of the TLS streams in `peer_tcp_bytes`. Direct runs leave this field blank. These profiles measure MPC sensitivity to server latency. A cross-protocol WAN comparison would also need equivalent network conditions on the ARE and TFHE links.

#### MPC changes by source line

| Source lines | Change in the comparison path |
|---|---|
| [benchmark.py, 55–74](scripts/benchmark.py#L55) | Add the public noise-owner ID to the compiler arguments and schedule name. Different owner positions consume the private input stream in a different order. |
| [Benchmark inputs](scripts/benchmark.py#L158) | Read the shared fixture, check its dimensions and distribute node noise by round for LCB. Other workloads use the designated owner. |
| [selection.mpc, 5–13](programs/selection.mpc#L5) | Validate the optional owner ID and size the comparison for a maximum noisy score of `N + 255`. |
| [selection.mpc, 17–23](programs/selection.mpc#L17) | Read the two shares of each vote. Immediately after the owner's vote, read the shares of one unsigned noise code per candidate. The existing tournament opens the smallest winning index. |
| [Distinct inputs](programs/distinct.mpc#L52) | Read one shared byte per holder and the designated holder’s signed noise. |
| [Distinct release](programs/distinct.mpc#L59) | Add the private offset to the count from the selected method and open the signed result. |
| [gausssum.mpc, 14–29](programs/gausssum.mpc#L14) | Add the owner’s signed secret noise to the sum and clamp before opening the scalar release. |
| [LCB program](programs/lcb.mpc#L15) | Read one data vector and one private node-noise vector per holder and open the signed noisy prefixes at the public release width. |
| [Benchmark results](scripts/benchmark.py#L200) | Check the release and attach the fixture ID and owner to the trial, holder and server records. Use `client_app_bytes_total` for traffic across all holders and `client_app_bytes_max` for the largest holder upload. `client_app_bytes` is holder zero's upload. |
| [Benchmark arguments](scripts/benchmark.py#L239) | Accept `--fixture-dir`, resolve the requested workload, dimensions and repetition to files, and check every required path before starting the grid. |
| [exp.slurm](exp.slurm#L4) | Route all four tasks to the shared fixture directory with five default client counts, a fresh per-job result directory and synchronized client submission. |

The ingress receiver accepts a width per holder. LCB uses equal-width rows for all holders. [Input staging](client/ingress.py#L158)

### Build and test physically separate preprocessing

The optional source build pins the same upstream commit, `113c4e47dd94bca9ecab029d2f0abe649bea5c52`, and builds the two Semi2k executables and their dependencies. On PACE the tested toolchain used GCC 12.3, Boost 1.82, CMake 3.31, GMP, OpenSSL and a local libsodium 1.0.20. Keep the modules loaded while running these native executables.

```bash
module load gcc/12.3.0 boost/1.82.0-atomic
mpc_native="$PWD/.local/MP-SPDZ-source"
MPC_BUILD_JOBS=6 taskset -c 18-23 scripts/build_mpspdz.sh "$mpc_native"
taskset -c 18-23 python3 scripts/check_file_prep.py --mp-spdz "$mpc_native" \
    --csv runs/file_preprocessing.csv
```

This check first runs `semi2k-offline.x` on both servers. After that pair exits, four new holders submit shares and exit. A new pair of `semi2k-party.x -F` processes consumes the party-specific preprocessing files, checks the answer and discards all remaining material. The ordinary benchmark uses the VM's live OT preprocessing and phase counters. [Upstream preprocessing workflow](https://github.com/data61/MP-SPDZ/tree/v0.4.4#preprocessing-as-required)

## Mechanisms and inputs

For LCB, shared-fixture mode appends each node’s noise to the corresponding holder’s row. Other shared fixtures append the noise to the designated holder’s row. The two servers input shares of each noise coordinate, and the compiled program adds the resulting secret values in the ring before opening the result. The fixed offsets below describe the original preflight mode.

- **Selection.** Each holder contributes a binary vector of width `d`. The benchmark uses the one-hot votes from the ARE experimental model, and the correctness suite includes a general binary-vector case. The program privately sums each column, adds fixed shifted offsets `[128, 130, 130, 127]` repeated across candidates, and uses an arithmetic comparison tournament. A strict comparison gives ties to the lowest index. The only public result is the zero-based winner. [ARE circuit](../are-protocol/circuits/build_dp_selection.h) · [MPC program](programs/selection.mpc)
- **Distinct elements.** The benchmark runs both `bitonic_sort` and `byte_presence` against the same byte rows and signed offset. Sorting counts changes between consecutive sorted bytes. Byte presence counts which of the 256 byte values occur. Both open the noisy count. Select either method with `--distinct-methods` and compare the `distinct_circuit` column. [MPC program](programs/distinct.mpc)
- **Gaussian sum.** Each holder submits one unsigned value. The designated holder appends a signed noise value to its row. The program adds that value under MPC and opens the result clamped to `[0, N × (2^K − 1)]`, matching the ARE circuit. [MPC program](programs/gausssum.mpc)
- **Linear contextual bandits.** Each holder submits one round of `d + d²` unsigned statistics and one independent noise draw per coordinate of its Fenwick node. The standalone benchmark samples on the holder. The shared fixture provides the same draws to both backends for correctness tests. MPC adds the secret shares in its 64-bit ring and discards the unused high bits before opening each prefix. CSV output identifies the noise source, width and scale. [Mechanism and calibration](../../README.md#shared-inputs-for-are-mpc-and-fhe) · [MPC program](programs/lcb.mpc)

Each holder obtains a fresh OS-random 64-bit mask per coordinate. The two collectors stage independently received shares in the supported MP-SPDZ private input format. The VMs call `sint.get_input_from(party)` and add the two private values inside MPC. The standard external-client protocol obtains masks from the servers before the holder can send its masked inputs. Staging decouples submission from VM startup and eliminates that dependency. The measured collectors use local Unix datagrams. The adapter also accepts IPv4 endpoints on pre-established private authenticated channels. [Client protocol and commands](client/README.md) · [Upstream external-client interface](https://mp-spdz.readthedocs.io/en/stable/client-interface.html)

### Check the original ARE Boolean circuits

The optional clear evaluator feeds the same public fixture bits to the existing ARE builders and decodes their output wires. The core MPC install is independent of these C++ dependencies. Supply absolute `MCL_DIR` and `EMP_DIR` install prefixes for mcl v3.08 and EMP-tool 0.3.0. [Repository dependency instructions](../../README.md)

```bash
module load gcc/12.3.0
taskset -c 12-15 g++ -std=c++17 -O1 -maes -mpclmul -mssse3 \
    -I../are-protocol -I../are-protocol/ot -I"$MCL_DIR/include" -I"$EMP_DIR/include" \
    checks/are_circuit.cpp "$MCL_DIR/lib/libmcl.a" -L"$EMP_DIR/lib" \
    -Wl,-rpath,"$EMP_DIR/lib" -lemp-tool -lcrypto -lpthread -o /tmp/mpc-baseline-are-checker
taskset -c 12-15 python3 checks/compare_are.py --checker /tmp/mpc-baseline-are-checker \
    --output runs/are_check.csv
```

## Read the data

- [runs.csv](benchmark/csv/runs.csv) has one row per trial, the expected and actual releases, client CPU summaries, ingress wall time, cold server wall time and end-to-end wall time.
- The Phoenix `runs.csv` also includes total and peak client upload bytes, maximum VM setup, preprocessing, online, input-and-computation, and reveal timers across the parties, plus phase bytes and rounds. The `inputs_compute_s` and `reveal_s` workload timers overlap the VM phase timers. LCB releases are flattened JSON arrays. For fresh private draws the `expected` field is null. Shared fixtures and fixed tests include an independently computed expected release.
- [Synchronized-holder runs](benchmark/csv/ready/runs.csv) additionally report `release_to_exit_s` from the simultaneous release of pre-launched holders through both VM exits. The local harness gate only schedules the public fixture. The collectors receive the same two-message-per-holder protocol. This directory also has per-holder and per-server rows.
- [clients.csv](benchmark/csv/clients.csv) has one row per external holder, including sharing/framing CPU time, submission elapsed time, application bytes sent and process RSS. [servers.csv](benchmark/csv/servers.csv) has each party's native phase statistics, timed final reveal, setup time and GNU time peak RSS.
- [transport.csv](benchmark/csv/transport.csv) counts actual bidirectional TCP stream bytes in separate proxy-assisted runs. [file_preprocessing.csv](benchmark/csv/file_preprocessing.csv) records the native separate-phase checks, including timed pairs, file sizes and consumed material.

Open [visualize.ipynb](visualize.ipynb) with Jupyter and Matplotlib to plot the checked-in CSVs. On PACE, the following command also renders the [figure](benchmark/fig/preflight.png).

```bash
module load anaconda3/2023.03
taskset -c 12-13 python -m jupyter nbconvert --to notebook --execute visualize.ipynb \
    --output /tmp/mpc-preflight-executed.ipynb
```
