# Shepherd revision, file by file

This review covers 99 paths from commit `f4572d9`, immediately before standalone secure-shuffler work, through the current working tree. It includes the committed shuffler, MPC and FHE baselines and subsequent circuit, aggregation and experiment changes. “Working tree” marks files with additional local changes after the current commit `0de70f0`. A saved measurement or plot is a historical artifact.

## Five-workload experiment

Each of eight sizes (8, 16, 32, 64, 128, 256, 512, 1,024 clients) gets five separate ARE jobs. Each job has one shared r01 fixture and runs unbal, then min_max_in, sequentially on one node. The two distinct jobs read the same fixture. A complete grid produces 40 job IDs, 80 arm results and uses 32 input fixtures. A single repetition per cell gives one timing observation per arm. A per-client median can still be calculated across clients within an arm.

The fixed settings are 184 shares per mask, 12 allocated CPUs, one OpenMP thread per client process, 768 GiB per job and 48 hours shared by both arms. Gaussian sum, distinct and LCB have eight-bit unsigned data. Selection has eight candidates, binary votes and eight-bit noise codes. LCB uses dimension two, six coordinates per round and one node-noise holder per round. The other fixtures specify holder zero. The allocations can produce contention at large client counts. These are single-node loopback timings.

The current shuffler retains all ciphertexts. At 512 and 1,024 clients the balanced bitonic ciphertexts plus record objects alone exceed 768 GiB. The requested grid still attempts those jobs. Both arms have independent output directories. Completed results persist if a later step runs out of memory or time. Phoenix runtime and peak resident memory require measurements.

The controlled fixtures are synthetic plaintext data visible to the local benchmark harness. A deployment requires private noise and fresh protocol randomness. The noisy-node LCB reconstruction assumes the evaluator may see all prefixes. A node-noise holder with access to the public releases can recover its interval sum. The two ARE arms hold circuit and encoding fixed while changing the gate partition. The network single-garbler arm uses the same scalar-mask implementation. MPC/FHE distinct use pairwise equality for the same release. The current FHE runner covers selection and distinct.

## Submission and shared fixtures

| File | Status | Change |
|---|---|---|
| [.gitignore](.gitignore) | Working tree | Excludes generated binaries, local dependencies, run directories and machine artifacts. Allows the masked input-share regression source into version control. |
| [README.md](README.md) | Working tree | Adds build instructions, workload definitions, shared-fixture conventions, wire counts, security assumptions, timing boundaries, resource estimates and Phoenix launch instructions. |
| [SHEPHERD_CODE_REVIEW.md](SHEPHERD_CODE_REVIEW.md) | Working tree | Collects the revision history by file and records the five-workload experiment design. |
| [scripts/comparison_fixtures.py](scripts/comparison_fixtures.py) | Working tree | Generates or validates private versioned fixtures containing data rows, sampled noise and expected releases. Uses the same distinct fixture for both algorithms. Routes LCB node noise by round in ARE and keeps the single-holder convention available to MPC. Normalizes distinct's public +1 on decoding. |
| [src/are-protocol-network/exp.slurm](src/are-protocol-network/exp.slurm) | Working tree | Runs an existing raw or shared fixture case on Phoenix. The paired path runs unbal first and min_max_in second on one allocation and writes separate result directories. Distinct jobs accept an explicit method as a positional argument. The grid overrides the generic script's default memory and time. |
| [src/are-protocol-network/submit_comparison.py](src/are-protocol-network/submit_comparison.py) | Working tree | Builds the exact 40-cell grid, reuses the 32 fixture files, pins distinct methods, requests 12 CPUs and 768 GiB per job, respects the user's 50-job limit and records accepted IDs so a partial submission can resume. |

## Network ARE

| File | Status | Change |
|---|---|---|
| [src/are-protocol-network/CIRCUIT_STATS.md](src/are-protocol-network/CIRCUIT_STATS.md) | Committed | Moves circuit statistics and gate-dump examples to the public setup binary. |
| [src/are-protocol-network/Makefile](src/are-protocol-network/Makefile) | Working tree | Builds public setup, clients, evaluator and shuffler with the required libraries, wires in masked-aggregation and circuit headers, and adds regression test targets. |
| [src/are-protocol-network/setup.cpp](src/are-protocol-network/setup.cpp) | Working tree | Builds the public circuit before partitioning its gates, validates ownership and writes per-client partitions and key material. Defaults to 184 shares and bitonic distinct at all sizes. Records the explicit distinct method or Fenwick-node layout in the setup. |
| [src/are-protocol-network/generate_input_owners.py](src/are-protocol-network/generate_input_owners.py) | Working tree | Generates per-wire owner files. For one-round-per-client LCB, each client owns its data and corresponding node noise. Selection, Gaussian sum and distinct use a designated noise holder. |
| [src/are-protocol-network/gaussian_noise.h](src/are-protocol-network/gaussian_noise.h) | Committed | Calibrates and samples the finite-precision discrete Gaussian, bounds the draw and supplies the holder's encoded input and constant wire. |
| [src/are-protocol-network/workload_noise.h](src/are-protocol-network/workload_noise.h) | Working tree | Samples bounded Gumbel or signed Laplace noise locally when requested. Supports complete LCB noise words owned by separate clients and earlier single-owner setups. Shared-fixture runs read pre-sampled values. |
| [src/are-protocol-network/net_serialize.h](src/are-protocol-network/net_serialize.h) | Working tree | Carries partition and public experiment metadata, input ownership and contribution order, disk setup I/O, synchronization, and input/boundary tags. Uses the separate masked-aggregation implementation for these encodings. |
| [src/are-protocol-network/masked_aggregation.h](src/are-protocol-network/masked_aggregation.h) | Working tree | Masks both BN254 triples and sends them directly. Shuffles additive shares for six scalar masks, plus XOR shares for boundary pairs. Checks incoming payloads and expected contribution counts before removing the masks. |
| [src/are-protocol-network/client.cpp](src/are-protocol-network/client.cpp) | Working tree | Reads its saved partition and private bits, garbles its assigned gates and encodes inputs and boundaries. Sends masked triples directly and encrypted mask shares to the shuffler. Reports wire bytes and timed phases, including preparation for legacy LCB increments. |
| [src/are-protocol-network/evaluator.cpp](src/are-protocol-network/evaluator.cpp) | Working tree | Reads public partitions, masked client encodings and the shuffled batch. Validates, unmasks and decodes contributions, evaluates the circuit and reconstructs LCB prefixes inside the evaluation timer. Records the actual circuit and shares used. |
| [src/are-protocol-network/lcb_nodes.h](src/are-protocol-network/lcb_nodes.h) | Working tree | Builds private Fenwick interval sums, adds each node's signed noise, then reconstructs the complete authorized prefix sequence from the noisy nodes. |
| [src/are-protocol-network/lcb_increments.h](src/are-protocol-network/lcb_increments.h) | Working tree | Implements shared LCB layout and signed-bit helpers and the former single-holder noise-difference encoding and prefix reconstruction for saved setups. |
| [src/are-protocol-network/distinct_presence.h](src/are-protocol-network/distinct_presence.h) | Working tree | Adds an optional circuit for eight-bit values. Computes presence over the 256 possible bytes, in groups of 32, using all clients in each group. Only the noisy count is released. |
| [src/are-protocol-network/launch.sh](src/are-protocol-network/launch.sh) | Committed | Routes the local network launch through the setup-aware Python experiment driver. |
| [src/are-protocol-network/run_benchmarks.sh](src/are-protocol-network/run_benchmarks.sh) | Working tree | Sweeps explicit circuit, partition and client counts with public ownership files, collects per-client and online results, and defaults to 184 shares. |
| [src/are-protocol-network/run_experiment.py](src/are-protocol-network/run_experiment.py) | Working tree | Stages the setup and fixture inputs, starts separate processes, synchronizes the online interval, checks the released value, and writes online and per-client CSVs. Logs the actual distinct circuit, LCB variant and aggregation settings. |

## ARE circuits, primitives and tests

| File | Status | Change |
|---|---|---|
| [src/are-protocol/circuits/build_distinct_elements.h](src/are-protocol/circuits/build_distinct_elements.h) | Committed | Keeps bitonic sorting and adjacent-change counting. Corrects signed noise addition, zero extension of the unsigned count, and the fixed signed output width. The raw output represents count minus one plus noise. |
| [src/are-protocol/circuits/build_distinct_elements_histogram.h](src/are-protocol/circuits/build_distinct_elements_histogram.h) | Committed | Corrects zero/sign extension and noisy output width in the separately named historical histogram circuit. The five-job series uses the new byte-presence builder for its second distinct variant. |
| [src/are-protocol/circuits/build_dp_selection.h](src/are-protocol/circuits/build_dp_selection.h) | Committed | Reworks selection into per-candidate score accumulation and an argmax tournament. Includes the noise inputs and deterministic tie handling. |
| [src/are-protocol/circuits/build_linear_contextual.h](src/are-protocol/circuits/build_linear_contextual.h) | Committed | Corrects signed addition, extension and output bits in the earlier Fenwick prefix circuit for LCB. |
| [src/are-protocol/metrics.h](src/are-protocol/metrics.h) | Working tree | Includes input preparation in timed client phases and CSV output. Tracks share messages and wire bytes alongside per-client garbling, input and boundary costs. |
| [src/are-protocol/ot/permxor_are.h](src/are-protocol/ot/permxor_are.h) | Committed | Generates private permutation/XOR bits from the common cryptographic randomness helper. |
| [src/are-protocol/ot/rabin_ot_are.h](src/are-protocol/ot/rabin_ot_are.h) | Committed | Adds checked OpenSSL private randomness and uniform scalar sampling in the actual field order; uses these draws in the Rabin OT encoding. |
| [src/are-protocol/ot/string_ot_are.h](src/are-protocol/ot/string_ot_are.h) | Committed | Uses private random bytes for the sender's random choice and updates the sender-encoding representation. |
| [src/are-protocol/test/test_distinct.cpp](src/are-protocol/test/test_distinct.cpp) | Working tree | Checks both distinct circuits against the plaintext set cardinality plus signed noise, including duplicates and different noise widths. |
| [src/are-protocol/test/test_input_shares.cpp](src/are-protocol/test/test_input_shares.cpp) | Working tree | Tests masked input and boundary aggregation, decoded selections and rejection of corrupted, missing or excess contributions. |
| [src/are-protocol/test/test_lcb.cpp](src/are-protocol/test/test_lcb.cpp) | Working tree | Compares noisy-node and legacy increment circuits against a direct signed prefix oracle, also checking the earlier circuit on small cases. |
| [src/are-protocol/test/test_selection.cpp](src/are-protocol/test/test_selection.cpp) | Committed | Checks tournament selection, tie behavior and score construction against reference results. |

## Secure shuffler

| File | Status | Change |
|---|---|---|
| [src/secure-shuffler/.gitignore](src/secure-shuffler/.gitignore) | Committed | Excludes locally built shuffler artifacts. |
| [src/secure-shuffler/Makefile](src/secure-shuffler/Makefile) | Committed | Builds standalone shuffler tests and the benchmarking executable with libsodium. |
| [src/secure-shuffler/PREFLIGHT.md](src/secure-shuffler/PREFLIGHT.md) | Working tree | Records earlier preflight results and their measurement boundaries, and identifies the older wire format. |
| [src/secure-shuffler/README.md](src/secure-shuffler/README.md) | Working tree | Documents the shuffler architecture, key roles, finite batch, build steps, masked wire format and standalone and integrated benchmarks. |
| [src/secure-shuffler/crypto.h](src/secure-shuffler/crypto.h) | Committed | Provides libsodium initialization, public-key sealed-box encryption by clients and keyholder decryption with validation. |
| [src/secure-shuffler/shuffler.h](src/secure-shuffler/shuffler.h) | Working tree | Buffers ciphertexts and permutes them with Fisher–Yates. Uses unbiased wider indexing beyond the 32-bit bound. The entire batch is resident in memory. |
| [src/secure-shuffler/benchmark.cpp](src/secure-shuffler/benchmark.cpp) | Working tree | Separately times encryption, ingress, permutation and decryption, records traffic and accepts large message counts split across workers. |
| [src/secure-shuffler/test.cpp](src/secure-shuffler/test.cpp) | Working tree | Tests encryption and rejection, small permutations, batches and unbiased index generation around the 32-bit boundary. |
| [src/secure-shuffler/integration/Makefile](src/secure-shuffler/integration/Makefile) | Committed | Delegates to the network Makefile to build the setup, client, evaluator and shuffler binaries for the integration. |
| [src/secure-shuffler/integration/client_send_shares.h](src/secure-shuffler/integration/client_send_shares.h) | Working tree | Seals and frames shuffled shares, sends the directly masked triples, and records client encryption, write times and bytes on each route. |
| [src/secure-shuffler/integration/evaluator_receive_shares.h](src/secure-shuffler/integration/evaluator_receive_shares.h) | Working tree | Derives expected tags and contributor counts from public partitions and groups decrypted shares. Combines them with direct contributions and rejects inconsistent aggregation input. |
| [src/secure-shuffler/integration/relay.cpp](src/secure-shuffler/integration/relay.cpp) | Working tree | Accepts per-client ciphertext streams, shuffles one flat batch and sends it to the evaluator; records ingress, permutation, records and bytes. Its executable is named relay. |
| [src/secure-shuffler/integration/run_gaussian.py](src/secure-shuffler/integration/run_gaussian.py) | Working tree | Runs known-answer Gaussian network preflights and checks the releases and end-to-end counts, framing and bytes for the scalar-mask format. |
| [src/secure-shuffler/visualize.ipynb](src/secure-shuffler/visualize.ipynb) | Committed | Plots standalone shuffler preflight timings, communication volume and throughput from the stored results. |
| [src/secure-shuffler/benchmark/csv/p2-preflight.csv](src/secure-shuffler/benchmark/csv/p2-preflight.csv) | Committed | Standalone shuffler preflight measurements at the earlier serialized message sizes. |
| [src/secure-shuffler/benchmark/fig/communication-volume.png](src/secure-shuffler/benchmark/fig/communication-volume.png) | Committed | Historical chart of shuffler communication volume. |
| [src/secure-shuffler/benchmark/fig/component-times.png](src/secure-shuffler/benchmark/fig/component-times.png) | Committed | Historical chart of shuffler stage timings. |
| [src/secure-shuffler/benchmark/fig/thread-throughput.png](src/secure-shuffler/benchmark/fig/thread-throughput.png) | Committed | Historical chart of throughput versus thread count. |
| [src/secure-shuffler/integration/results/gaussian-preflight.csv](src/secure-shuffler/integration/results/gaussian-preflight.csv) | Committed | Stored earlier Gaussian network preflight outputs, role timings and transfer counts. |

## Outsourced MPC

| File | Status | Change |
|---|---|---|
| [src/mpc-baseline/.gitignore](src/mpc-baseline/.gitignore) | Committed | Excludes local MP-SPDZ installations, build products and run artifacts. |
| [src/mpc-baseline/README.md](src/mpc-baseline/README.md) | Committed | Documents the outsourced two-party Semi2k experiment, security and timing assumptions, four workloads, shared inputs and job commands. |
| [src/mpc-baseline/PREFLIGHT.md](src/mpc-baseline/PREFLIGHT.md) | Committed | Records earlier Semi2k correctness, timing, preprocessing and transport measurements with their experimental assumptions. |
| [src/mpc-baseline/client/README.md](src/mpc-baseline/client/README.md) | Committed | Describes the holder processes, additive shares sent to two servers and the input-staging boundary in the benchmark. |
| [src/mpc-baseline/client/ingress.py](src/mpc-baseline/client/ingress.py) | Committed | Splits holder inputs in the ring, sends one framed message to each ingress endpoint and stages the received shares for MP-SPDZ. Supports serial or already-started holder processes. |
| [src/mpc-baseline/programs/selection.mpc](src/mpc-baseline/programs/selection.mpc) | Committed | Reconstructs secret-shared votes inside MPC, adds candidate noise and releases the chosen candidate with deterministic tie handling. |
| [src/mpc-baseline/programs/distinct.mpc](src/mpc-baseline/programs/distinct.mpc) | Committed | Counts each byte once by comparing it to earlier inputs, adds the signed offset and releases the noisy count. Uses pairwise equality rather than the ARE sorting or presence circuit. |
| [src/mpc-baseline/programs/gausssum.mpc](src/mpc-baseline/programs/gausssum.mpc) | Committed | Reads shared unsigned inputs and the holder's Gaussian draw, adds them privately, applies bounded release semantics and reveals the result. |
| [src/mpc-baseline/programs/lcb.mpc](src/mpc-baseline/programs/lcb.mpc) | Committed | Reads shared data and the designated holder's node noises, reconstructs all noisy Fenwick prefixes and checks they fit the signed ring. |
| [src/mpc-baseline/programs/reference.py](src/mpc-baseline/programs/reference.py) | Committed | Implements plaintext workload oracles and synthetic test cases, including clamping, signed prefix noise and configurable ownership. |
| [src/mpc-baseline/checks/are_circuit.cpp](src/mpc-baseline/checks/are_circuit.cpp) | Committed | Evaluates the ARE selection and distinct circuits in plaintext for cross-implementation checks. |
| [src/mpc-baseline/checks/compare_are.py](src/mpc-baseline/checks/compare_are.py) | Committed | Compares ARE circuit outputs with MPC plaintext references and records the comparisons. |
| [src/mpc-baseline/scripts/install_mpspdz.sh](src/mpc-baseline/scripts/install_mpspdz.sh) | Committed | Installs the pinned MP-SPDZ version and builds the necessary Semi2k runtime. |
| [src/mpc-baseline/scripts/build_mpspdz.sh](src/mpc-baseline/scripts/build_mpspdz.sh) | Committed | Builds the separate Semi2k drivers used to check preprocessing and online runs. |
| [src/mpc-baseline/scripts/benchmark.py](src/mpc-baseline/scripts/benchmark.py) | Committed | Compiles and launches workload-specific two-server runs, stages fixture or generated inputs, checks releases, and records timing, communication and role metrics in CSVs. |
| [src/mpc-baseline/scripts/check_file_prep.py](src/mpc-baseline/scripts/check_file_prep.py) | Committed | Runs a separate offline/online preprocessing check and records preprocessing file sizes and consumption. |
| [src/mpc-baseline/scripts/measure_traffic.py](src/mpc-baseline/scripts/measure_traffic.py) | Committed | Runs separate transport measurements outside the timed experiments and records inter-server traffic. |
| [src/mpc-baseline/scripts/peer_meter.py](src/mpc-baseline/scripts/peer_meter.py) | Committed | Counts bidirectional bytes on the local inter-party streams used for transport measurements. |
| [src/mpc-baseline/exp.slurm](src/mpc-baseline/exp.slurm) | Working tree | Dispatches the four MPC workloads as an array with fixture support, per-job output paths and a 100 GiB default memory request. The new 40 jobs execute ARE. |
| [src/mpc-baseline/visualize.ipynb](src/mpc-baseline/visualize.ipynb) | Committed | Visualizes the Semi2k benchmark and preflight CSV results. |
| [src/mpc-baseline/benchmark/csv/are_check.csv](src/mpc-baseline/benchmark/csv/are_check.csv) | Committed | Stored cross-checks against ARE plaintext outputs. |
| [src/mpc-baseline/benchmark/csv/clients.csv](src/mpc-baseline/benchmark/csv/clients.csv) | Committed | Historical holder-level metrics from the original MPC launch configuration. |
| [src/mpc-baseline/benchmark/csv/runs.csv](src/mpc-baseline/benchmark/csv/runs.csv) | Committed | Historical per-run MPC outputs and timing summaries. |
| [src/mpc-baseline/benchmark/csv/servers.csv](src/mpc-baseline/benchmark/csv/servers.csv) | Committed | Historical per-server metrics from those runs. |
| [src/mpc-baseline/benchmark/csv/ready/clients.csv](src/mpc-baseline/benchmark/csv/ready/clients.csv) | Committed | Holder-level results with processes ready before release. |
| [src/mpc-baseline/benchmark/csv/ready/runs.csv](src/mpc-baseline/benchmark/csv/ready/runs.csv) | Committed | Per-run outputs and timing for ready-holder trials. |
| [src/mpc-baseline/benchmark/csv/ready/servers.csv](src/mpc-baseline/benchmark/csv/ready/servers.csv) | Committed | Per-server metrics for the ready-holder trials. |
| [src/mpc-baseline/benchmark/csv/file_preprocessing.csv](src/mpc-baseline/benchmark/csv/file_preprocessing.csv) | Committed | Recorded preprocessing consumption and offline/online wall times from separate checks. |
| [src/mpc-baseline/benchmark/csv/transport.csv](src/mpc-baseline/benchmark/csv/transport.csv) | Committed | Recorded byte counts from the separate inter-party transport measurement. |
| [src/mpc-baseline/benchmark/fig/preflight.png](src/mpc-baseline/benchmark/fig/preflight.png) | Committed | Saved chart of the MPC preflight measurements. |

## FHE

| File | Status | Change |
|---|---|---|
| [src/fhe-baseline/.gitignore](src/fhe-baseline/.gitignore) | Committed | Excludes local Rust build artifacts. |
| [src/fhe-baseline/Cargo.toml](src/fhe-baseline/Cargo.toml) | Committed | Defines the CPU integer TFHE-rs baseline with pinned TFHE and serialization versions and Rayon for parallel execution. |
| [src/fhe-baseline/Cargo.lock](src/fhe-baseline/Cargo.lock) | Committed | Records resolved dependency versions for reproducible Rust builds. |
| [src/fhe-baseline/README.md](src/fhe-baseline/README.md) | Committed | Documents CPU builds, shared selection and distinct fixtures, encryption, homomorphic evaluation, decryption and timing conventions. |
| [src/fhe-baseline/PREFLIGHT.md](src/fhe-baseline/PREFLIGHT.md) | Committed | Records the original CPU FHE preflight conditions and measured results. |
| [src/fhe-baseline/checks/are_reference.cpp](src/fhe-baseline/checks/are_reference.cpp) | Committed | Checks selection and normalized distinct results against the corresponding plaintext ARE circuit. |
| [src/fhe-baseline/src/main.rs](src/fhe-baseline/src/main.rs) | Committed | Generates keys, encrypts each holder's submission, evaluates with the server key, decrypts the release, validates results and records setup and online measurements. |
| [src/fhe-baseline/src/fixture.rs](src/fhe-baseline/src/fixture.rs) | Committed | Parses and validates shared selection and distinct fixtures and normalizes inputs and signed noise for the Rust workloads. |
| [src/fhe-baseline/src/selection.rs](src/fhe-baseline/src/selection.rs) | Committed | Evaluates noisy encrypted candidate scores and argmax, including tie handling and wider scores for larger client counts. |
| [src/fhe-baseline/src/distinct.rs](src/fhe-baseline/src/distinct.rs) | Committed | Compares encrypted bytes with preceding values to count first occurrences. Provides a plaintext reference and signed-noise tests. |
| [src/fhe-baseline/visualize.ipynb](src/fhe-baseline/visualize.ipynb) | Committed | Plots FHE preflight results from the stored measurements. |
| [src/fhe-baseline/benchmark/csv/preflight.csv](src/fhe-baseline/benchmark/csv/preflight.csv) | Committed | Historical selection and distinct online measurements for the initial grid. |
| [src/fhe-baseline/benchmark/csv/setup.csv](src/fhe-baseline/benchmark/csv/setup.csv) | Committed | Setup and key measurements accompanying the initial FHE preflight. |
| [src/fhe-baseline/benchmark/csv/optional16/preflight.csv](src/fhe-baseline/benchmark/csv/optional16/preflight.csv) | Committed | Separate optional 16-client online preflight measurements. |
| [src/fhe-baseline/benchmark/csv/optional16/setup.csv](src/fhe-baseline/benchmark/csv/optional16/setup.csv) | Committed | Setup and key measurements for the optional 16-client preflight. |
| [src/fhe-baseline/benchmark/fig/preflight.png](src/fhe-baseline/benchmark/fig/preflight.png) | Committed | Saved chart of the FHE preflight measurements. |
