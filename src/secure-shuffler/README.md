# Standalone encrypted shuffler

The standalone sealed-box benchmark encrypts each message to the analyzer’s public key. The network ARE benchmark uses common-key encryption by default. The shuffler buffers the opaque records from all clients, discards sender metadata, and returns a single permuted batch. The analyzer opens each record. All three roles run in one process for this correctness prototype. The interface follows the intermediary described by Gascón et al. and the separation of encoder, shuffler and analyzer in Cobalt. The paper’s secure aggregation and PIR protocols are separate from this transport architecture. [Gascón et al., CCS 2024, introduction](https://eprint.iacr.org/2024/870) · [Cobalt architecture](https://fuchsia.googlesource.com/cobalt/+/1c50159099b244f624f7558dbd70683d2f4f3911/README.md)

## Build and test

Use a C++17 compiler, GNU Make, `pkg-config`, and libsodium 1.0.19 or newer with development headers. From the repository root:

```bash
# If your system only provides libsodium 1.0.18:
bash scripts/install_libsodium.sh "$PWD/src/utils/libsodium/install"
export PKG_CONFIG_PATH="$PWD/src/utils/libsodium/install/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export LD_LIBRARY_PATH="$PWD/src/utils/libsodium/install/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cd src/secure-shuffler
pkg-config --modversion libsodium
make test
```

If the system already provides a compatible libsodium, skip the install and exports. `make` builds `bin/test`. `make test` also runs it and exits nonzero on a failed check. Both commands work independently of the ARE directories, notebooks, and data.

## Interface and message format

```cpp
#include "shuffler.h"
using namespace secure_shuffler;

void example() {
    Analyzer analyzer;
    Client alice(analyzer.public_key()), bob(analyzer.public_key());
    Shuffler shuffler;
    shuffler.submit(alice.encrypt(Bytes{1, 0, 2}), "alice");
    shuffler.submit(bob.encrypt(Bytes{3}), "bob");
    for (const Bytes& sealed : shuffler.flush()) {
        Bytes message = analyzer.decrypt(sealed);
        // Consume one recovered message.
    }
}
```

- `crypto.h` defines `Client` and `Analyzer`. In the sealed-box example above the analyzer generates a key pair with `crypto_box_keypair`. Only its public key is exported. Each `encrypt` call uses `crypto_box_seal` with a fresh ephemeral key. `decrypt` calls `crypto_box_seal_open` and throws `std::invalid_argument` for a malformed box, a failed integrity check, or a recipient-key mismatch. The analyzer wipes its secret key on destruction.
- A plaintext is an arbitrary byte string, including the empty string. A sealed box consists of a 32-byte ephemeral X25519 public key, a 16-byte Poly1305 tag, and the XSalsa20-encrypted payload. The overhead is exactly 48 bytes. Libsodium derives the nonce from the ephemeral and recipient public keys. The caller supplies one complete box per record. [Libsodium sealed boxes](https://doc.libsodium.org/public-key_cryptography/sealed_boxes)
- `shuffler.h` accepts one ciphertext and optional ingress metadata per `submit`. It stores only the ciphertext, without a sender field or a per-client sub-batch. `flush()` empties the queue and transfers a flat vector to the caller for delivery. With multiple workers, a large batch is split in place using one independent random bit per record. The two disjoint groups are shuffled concurrently. Conditional on the left group’s size, every subset of that size is equally likely. Uniform permutations within both groups therefore give a uniform permutation of the whole batch. Each small group uses Fisher–Yates with unbiased indices drawn from libsodium. Group membership is independent of client identity. The full batch resides in memory. Empty and singleton batches are valid. Any ordering, including the input ordering, is a possible outcome. [Libsodium random data](https://doc.libsodium.org/generating_random_data)

## Trust and observable metadata

In sealed-box mode clients must receive the authentic analyzer public key. The model assumes an honest shuffler that mixes the full batch, discards sender associations, and does not collude with the analyzer. The analyzer controls the private key. C++ role separation in one address space exercises the interfaces only. Deployment would require separate trust domains.

The shuffler can observe arrivals, sender information at ingress, lengths, and batch size. The analyzer sees record lengths and plaintexts, which may themselves identify a sender. Unpadded lengths, timing, small batches, and logs can reveal links. Anyone observing the ciphertext bytes on both sides can match them exactly. Sealed boxes detect modifications to individual messages. Anyone with the public key can submit a new valid record, and a dishonest shuffler could insert, drop or replay complete boxes. P1 supplies neither sender authentication nor verifiable delivery. The shuffle alone gives no differential privacy guarantee.

## Correctness results

The single-process suite passed on PACE with GCC 12.3.0 and libsodium 1.0.18. A second run with AddressSanitizer and UndefinedBehaviorSanitizer also passed.

| Check | Cases exercised |
| --- | --- |
| Encryption and recovery | Eight binary payload sizes from 0 to 65,537 bytes, repeated encryption by one client and by two clients sharing the recipient public key |
| Integrity | Wrong analyzer, empty or truncated ciphertext, and separate bit flips in the ephemeral key, tag, and encrypted payload |
| Permutation | All six possible choices of Fisher–Yates draws for three distinct messages produce six distinct valid orders |
| Batch delivery | Sizes 0, 1, 2, 3, 7 and 64, exact ciphertext and recovered-plaintext multisets, repeated submissions of the same box, distinct encryptions of the same plaintext, and reuse after flush |

These checks establish the standalone feasibility needed for P2 benchmarking. They measure correctness only.

For benchmark setup, measurements, and reproduction commands, see [the preflight report](PREFLIGHT.md).

## Reproduce P2

From `src/secure-shuffler/`, use the libsodium environment described above. The following reproduces the historical group-share payload sizes. Use 42 plaintext bytes to benchmark the current mask-share record.

```bash
make test benchmark
out=$(mktemp -d)
./bin/benchmark --header > "$out/p2-preflight.csv"
for rep in 1 2 3; do
  for n in 1000 10000 100000; do
    for bytes in 972 1932; do
      for workers in 24 8 4 1; do
        ./bin/benchmark "$n" "$workers" "$bytes" "$rep" >> "$out/p2-preflight.csv" || exit 1
      done
    done
  done
done
```

To regenerate the plots for that run, use the PACE notebook environment from the repository README. These commands keep rerun outputs under `$out`:

```bash
mkdir -p "$out/benchmark/csv"
cp "$out/p2-preflight.csv" "$out/benchmark/csv/"
cp visualize.ipynb "$out/"
(cd "$out" && module load anaconda3/2023.03 && MPLBACKEND=Agg \
  jupyter nbconvert --to notebook --execute --ExecutePreprocessor.kernel_name=shuffle-dp-are \
  --output executed.ipynb visualize.ipynb)
```

The notebook reads the [raw CSV](benchmark/csv/p2-preflight.csv), takes medians across repetitions, and writes the [three figures](benchmark/fig/). Computation by component uses one worker. The throughput figure compares all worker counts.

## Reproduce the P3 loopback integration

The network Makefile builds setup, client, evaluator, and shuffler together. The integration Makefile delegates to the network build. Use the mcl v3.08 and EMP-tool 0.3.0 install prefixes from the [repository build instructions](../../README.md), plus the libsodium settings above. From the repository root:

```bash
export MCL_DIR="$PWD/src/utils/mcl/install"         # or your existing absolute prefix
export EMP_DIR="$PWD/src/utils/emp-tool/install"    # or your existing absolute prefix
export PKG_CONFIG_PATH=/usr/local/pace-apps/manual/packages/anaconda3/2023.03/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}  # PACE
make -j2 -C src/are-protocol-network MCL_DIR="$MCL_DIR" EMP_DIR="$EMP_DIR"
```

Setup writes the public partition and share encryption mode. For a common-key run the launcher privately gives the same fresh key to the evaluator and each honest client at startup. Each client sends its masked triples over its existing evaluator connection in public partition order. Each plaintext share contains an 8-byte tag, a 1-byte input/boundary identifier, a 1-byte coordinate and a 32-byte payload. The seventh boundary coordinate holds an independently shared 32-bit XOR mask with zero padding. The shuffler permutes the flat batch once. Restricting a uniform permutation to each disjoint coordinate list gives independent uniform orders for those lists. The evaluator combines the direct triples by tag and cancels the sums of their masks after receiving the shuffled shares. The common-key AEGIS-128L record uses a 16-byte random nonce and a 32-byte authentication tag, for 90 bytes per record. Sealed boxes use 90 bytes. Each hop adds a 4-byte length prefix. The timing window includes client encoding through decoding the result.

Set `tables` to the directory containing `lookup_12.mmap.bin` and `lookup_20.mmap.bin`. To create them if needed:

```bash
make -C src/are-protocol-network bin/gen_tables MCL_DIR="$MCL_DIR" EMP_DIR="$EMP_DIR"
tables=$(mktemp -d)
mkdir "$tables/bin"
src/are-protocol-network/bin/gen_tables "$tables"
tables="$tables/bin"
```

Run the six configurations in order with Python 3. Each run starts an evaluator/analyzer, a shuffler, and one real ARE client process per party. The harness writes an `--input-owners` file with one client ID per input wire, supplies each client its own test bits in wire order, checks the decoded output, and reconciles the record and byte counts. Client 0 supplies the fixed noise and constant for this test. For manual runs supply the ownership file and exactly the owned bits to each client. Select an unused local port range with `--base-port` (each case starts 32 ports after the previous one).

```bash
work=$(mktemp -d)
python3 src/secure-shuffler/integration/run_gaussian.py \
  --table-dir "$tables" --out "$work/run" --base-port 27400 \
  --clients 2 4 8 --partitions topo_bal unbal --omp 2
```

This is a single-host, semi-honest test with raw EMP TCP sockets. The runner connects to `127.0.0.1`; EMP's server implementation binds to all interfaces. Use a trusted allocation. The [preflight report](PREFLIGHT.md) explains what sender information the public ARE tags still reveal.
