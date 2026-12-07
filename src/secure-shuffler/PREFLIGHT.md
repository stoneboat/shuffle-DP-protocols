# Secure shuffler preflight

## P2 workload and measurement

Each P2 message represents one serialized Split-and-Mix share. The existing ARE serializer emits an 8-byte tag, either four (input) or two (boundary) encoded group-element triples, and a 4-byte mask share. Each BN254 triple occupies 480 bytes (32-byte G1, 64-byte G2, 384-byte GT). A probe of the actual input and boundary serializer calls with two shares per encoding confirmed the following lengths. [ARE serialization](../are-protocol-network/net_serialize.h)

| Individual share | Plaintext bytes | Sealed bytes, client to shuffler | Sealed bytes, shuffler to analyzer |
| --- | ---: | ---: | ---: |
| Input | 1,932 | 1,980 | 1,980 |
| Boundary | 972 | 1,020 | 1,020 |

Each hop forwards one complete sealed box per message. The per-hop communication estimate is the number of messages times the sealed size. Both hops together carry twice that amount. Estimates omit transport framing, acknowledgments, public key distribution, setup, garbled tables and output labels. P2 measures in-process wall time using synthetic payloads of the two verified lengths. It exercises real encryption, shuffling and decryption.

Measurements use a single PACE node with 24 allocated logical CPUs (Intel Xeon Gold 6226), GCC 12.3.0 and libsodium 1.0.18. The P1 baseline is `18586b1`.

Each CSV row is a fresh process and one full batch. Encryption and decryption independently use the requested worker count, including worker creation and joins. The shuffler moves the boxes into its queue and permutes them on one thread. `processing_s` spans these four consecutive stages. Fixture preparation, key generation and final plaintext checks fall outside that interval. `peak_rss_kib` is the Linux process high-water RSS, including the ciphertext and recovered-plaintext batches. Throughputs are completed messages divided by elapsed seconds in the indicated stage. The CSV reports wall time, process memory, and calculated sealed payload bytes per hop. The test uses no sockets.

### Reproduce P2

From `src/secure-shuffler/`, use the libsodium environment described in [the package README](README.md). The following creates a new CSV without overwriting the preflight run:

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

### P2 results and feasibility

All 72 runs passed round-trip checks (two sizes × three counts × four worker counts × three repetitions). At 100,000 messages, median times in seconds were:

| Share | Workers | Encrypt | Queue | Permute | Decrypt | End-to-end | Messages/s end-to-end | Peak RSS, MiB¹ |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Boundary | 1 | 10.052 | .003 | .037 | 5.383 | 15.475 | 6,462 | 204.3 |
| Boundary | 24 | .427 | .003 | .039 | .234 | .702 | 142,410 | 204.2 |
| Input | 1 | 10.206 | .003 | .037 | 5.498 | 15.742 | 6,352 | 387.4 |
| Input | 24 | .442 | .003 | .039 | .264 | .746 | 134,012 | 385.0 |

¹ Maximum RSS over the three repetitions in that row. Each time column is its own median. At 24 workers the three end-to-end times spanned 0.702–0.703 s (boundary) and 0.745–0.873 s (input).

This puts 100,000 messages within a second of CPU wall time on the allocated 24 cores. Encryption and decryption dominate. Each hop would carry 102 MB (boundary) or 198 MB (input) at that count, before transport overhead. These results support attempting small ARE experiments. A full ARE workload can exceed this grid: each input wire emits 16 × `shares` records, and each boundary transfer emits 32 × `shares` across its two contributors. Larger batch memory, channel bandwidth, and actual ARE stage costs still matter.
