# Balanced Additive Randomized Encodings for Shuffle Differential Privacy

We design and implement client-efficient, one-round, non-robust shuffle DP protocols whose privacy-accuracy trade-offs match the central model. In this model, all clients follow the protocol honestly and only the analyzer is adversarial.

In the unbalanced ARE scheme of Halevi et al., a single client garbles the entire circuit. Balanced ARE distributes the garbling work across all *n* clients. The key technical ingredient is a new permute-XOR (PX) ARE primitive that lets independently garbled subcircuits be spliced together at runtime.

## Repository layout

| Directory | Contents |
| --- | --- |
| [src/are-protocol](src/are-protocol/) | Shared circuit builders, oblivious transfer, tests, and the standalone implementation |
| [src/are-protocol-network](src/are-protocol-network/) | Circuit partitioning, clients, analyzer, and plotting notebook |
| [src/secure-shuffler](src/secure-shuffler/) | Encryption and shuffling of shares |
| [src/mpc-baseline](src/mpc-baseline/) | Outsourced MPC using the Semi2k protocol in MP-SPDZ |
| [src/fhe-baseline](src/fhe-baseline/) | Fully homomorphic encryption (FHE) using TFHE-rs |
| [scripts](scripts/) | Input generation, cluster jobs, and result collection |

## Build on Linux x86-64

Install the [C++ dependencies](src/are-protocol-network/README.md#dependencies), then build the network programs from the repository root.

```bash
make -C src/are-protocol-network -j4 ARCH=x86-64-v3
```

The network build uses the headers in `src/are-protocol`. You can skip building the standalone programs.

## Local tests

The Python tests cover noise generation, network delays, and cluster job setup. They run locally with Python 3.9 or later, even before you build ARE.

```bash
python3 -m unittest discover -s tests
```

After building ARE, run the C++ tests. The second command checks that the balanced and unbalanced circuits give the expected answers for 8 and 32 clients.

```bash
make -C src/are-protocol-network ARCH=x86-64-v3 test
python3 scripts/check_circuits.py --sizes 8 32
```

## Benchmarks

We evaluate the client-side and end-to-end computation and communication costs of our shuffle DP compiler on representative differentially private computations, including Gaussian Sum, Selection, Distinct Elements, and Linear Contextual Bandits. As baselines, we also implement the unbalanced ARE protocol of Halevi et al. and outsourced MPC and FHE protocols.

### Common input files

[Generate the input files once](src/are-protocol-network/README.md#common-input-files) so both ARE variants, MPC, and FHE use the same client data and noise. Each file also includes the expected answer.

### Running locally

You can run all four workloads on one Linux machine. Start with the eight-client examples for [ARE](src/are-protocol-network/README.md#run-locally), [MPC](src/mpc-baseline/README.md), and [FHE](src/fhe-baseline/README.md). They use the same Distinct Elements input file.

To [run several experiments in sequence](src/are-protocol-network/README.md#run-all-four-workloads-locally), choose a client count that fits your machine. Each ARE run starts all clients, the shuffler, and the analyzer at the same time.

### Running on a shared HPC cluster

We ran our experiments on Phoenix, Georgia Tech’s shared HPC cluster. The provided scripts use Slurm for job scheduling and assume a shared filesystem across compute nodes.

To run the experiments on another Slurm cluster, update the account, partitions, QoS, and module versions for your site. See the [cluster setup and execution instructions](src/are-protocol-network/README.md#experimental-setup-on-phoenix) for details.

## Visualize recorded results

The repository includes the [measurement CSVs](outputs/merged/) and [plots](src/are-protocol-network/benchmark/). To regenerate the plots and tables from the CSVs, install the Python packages and run [visualize_network.ipynb](src/are-protocol-network/visualize_network.ipynb) in Jupyter. You can skip the build and benchmarks.

```bash
python3 -m pip install -r requirements.txt
```
