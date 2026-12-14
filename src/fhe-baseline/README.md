# TFHE CPU benchmark

Each client encrypts its input under a shared public key. A single server evaluates the mechanism homomorphically, and a designated keyholder decrypts the result. These roles run in one Linux process using TFHE-rs 1.4.3. Clients encrypt in sequence.

## Run

Use Rust 1.91.1 and Cargo. Generate the [common input files](../are-protocol-network/README.md#common-input-files) first, then run these commands from `src/fhe-baseline`.

```bash
cargo build --release --locked -j4
cargo test --release --locked -j4 -- --test-threads=1
mkdir -p benchmark/phoenix-local
RAYON_NUM_THREADS=12 target/release/fhe-baseline benchmark/phoenix-local/example \
  fixtures ../../benchmark-inputs/shepherd-v1/distinct-n8-r01.txt
```

Use a new output directory. From the repository root, `bash scripts/phoenix.sh fhe` submits one job per client count. Each job uses the same keys for all four workloads. Distinct uses byte presence by default.

`setup.csv` records key costs, `clients.csv` records encryption and serialization time and bytes, and `preflight.csv` records checked results. `online_s` includes the client loop, homomorphic evaluation and decryption. It excludes key setup and network transfer.
