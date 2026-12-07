# Outsourced secret-sharing MPC baseline

Two MP-SPDZ Semi2k servers evaluate selection and distinct counting after the data holders have disconnected. Every holder sends one additive share to each server in a single application round. The package contains the programs, external input adapters, correctness oracles and PACE measurements. [Preflight results and assessment](PREFLIGHT.md)

## Reproduce the measurements

Run the following in `src/mpc-baseline` of the `experiment/mpc-baseline` worktree. The measured build is the official MP-SPDZ v0.4.4 Linux-adx release. The installer checks the archive and VM SHA-256 digests and retains the compiler, licenses and Semi2k VM. It needs x86-64 Linux with AES, AVX2, BMI2 and ADX. The runner uses Python 3.9+, OpenSSL, GNU time and two local TCP listeners. On this PACE allocation the MPC experiment used cores 12–23. Substitute an assigned CPU set of at most 12 cores on other hosts. [Pinned release](https://github.com/data61/MP-SPDZ/releases/tag/v0.4.4)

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

Choose fresh output paths when repeating the commands. The benchmark compiles the two `.mpc` files with `-R 64` in a temporary workspace and checks every release against Python. Each trial has fresh shares, disjoint server working directories and fresh preprocessing. Certificates and bytecode are prepared before the timed interval. The two VMs run with `-N 2 -p PARTY -ip HOSTFILE -e -v -b 1000 -IF PRIVATE_PREFIX PROGRAM`. Two servers are the only MPC parties, for all client counts.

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

- **Selection.** Each holder contributes a binary vector of width `d`. The benchmark uses the one-hot votes from the ARE experimental model, and the correctness suite includes a general binary-vector case. The program privately sums each column, adds fixed shifted offsets `[128, 130, 130, 127]` repeated across candidates, and uses an arithmetic comparison tournament. A strict comparison gives ties to the lowest index. The only public result is the zero-based winner. [ARE circuit](../are-protocol/circuits/build_dp_selection.h) · [MPC program](programs/selection.mpc)
- **Distinct elements.** Each holder contributes an unsigned byte. The program uses bounded secret equality and a balanced product to mark the first occurrence of each value. It sums the marks, adds the signed test offset `−2`, and opens the noisy count. The ARE sort circuit omits the first element and adds the unsigned eight-bit encoding of the signed fixture noise. For the −2 fixture, convert its raw result to the application release with `raw + 1 − 256`. The MPC program computes that signed release directly. The MPC implementation makes `N(N−1)/2` equality tests. [ARE circuit](../are-protocol/circuits/build_distinct_elements.h) · [MPC program](programs/distinct.mpc)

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
- [Synchronized-holder runs](benchmark/csv/ready/runs.csv) additionally report `release_to_exit_s` from the simultaneous release of pre-launched holders through both VM exits. The local harness gate only schedules the public fixture. The collectors receive the same two-message-per-holder protocol. This directory also has per-holder and per-server rows.
- [clients.csv](benchmark/csv/clients.csv) has one row per external holder, including sharing/framing CPU time, submission elapsed time, application bytes sent and process RSS. [servers.csv](benchmark/csv/servers.csv) has each party's native phase statistics, timed final reveal, setup time and GNU time peak RSS.
- [transport.csv](benchmark/csv/transport.csv) counts actual bidirectional TCP stream bytes in separate proxy-assisted runs. [file_preprocessing.csv](benchmark/csv/file_preprocessing.csv) records the native separate-phase checks, including timed pairs, file sizes and consumed material.

Open [visualize.ipynb](visualize.ipynb) with Jupyter and Matplotlib to plot the checked-in CSVs. On PACE, the following command also renders the [figure](benchmark/fig/preflight.png).

```bash
module load anaconda3/2023.03
taskset -c 12-13 python -m jupyter nbconvert --to notebook --execute visualize.ipynb \
    --output /tmp/mpc-preflight-executed.ipynb
```
