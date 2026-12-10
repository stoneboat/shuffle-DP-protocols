# Secure shuffler preflight

## P2 workload and measurement

The measurements below used the earlier group-share format. The current scalar-mask wire format is documented in the [P3 integration instructions](README.md#reproduce-the-p3-loopback-integration). Each P2 message represented one serialized Split-and-Mix share. That serializer emitted an 8-byte tag, either four (input) or two (boundary) encoded group-element triples, and a 4-byte mask share. Each BN254 triple occupies 480 bytes (32-byte G1, 64-byte G2, 384-byte GT). A probe of the actual input and boundary serializer calls with two shares per encoding confirmed the following lengths. [ARE serialization](../are-protocol-network/net_serialize.h)

| Individual share | Plaintext bytes | Sealed bytes, client to shuffler | Sealed bytes, shuffler to analyzer |
| --- | ---: | ---: | ---: |
| Input | 1,932 | 1,980 | 1,980 |
| Boundary | 972 | 1,020 | 1,020 |

Each hop forwards one complete sealed box per message. The per-hop communication estimate is the number of messages times the sealed size. Both hops together carry twice that amount. Estimates omit transport framing, acknowledgments, public key distribution, setup, garbled tables and output labels. P2 measures in-process wall time using synthetic payloads of the two verified lengths. Each process repeats a fixed binary payload, seals each record independently, and checks every recovered plaintext after timing.

Measurements use a single PACE node with 24 allocated logical CPUs (Intel Xeon Gold 6226), GCC 12.3.0 and libsodium 1.0.18. The P1 baseline is `18586b1`.

Each CSV row is a fresh process and one full batch. Encryption and decryption independently use the requested worker count, including worker creation and joins. The shuffler moves the boxes into its queue and permutes them on one thread. `processing_s` spans these four consecutive stages. Fixture preparation, key generation and final plaintext checks fall outside that interval. `peak_rss_kib` is the Linux process high-water RSS, including the ciphertext and recovered-plaintext batches. Throughputs are completed messages divided by elapsed seconds in the indicated stage. The CSV reports wall time, process memory, and calculated sealed payload bytes per hop. The test uses no sockets.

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

## P3 Gaussian-sum integration

**All six live loopback runs decoded the independently expected answer.** P3 extends the verified P2 commit `dba7507` using mcl v3.08 and EMP-tool 0.3.0. Each ARE client serialized its actual input and boundary Split-and-Mix shares, sealed them individually, and sent them to a dedicated shuffler process. The shuffler buffered one flat batch and forwarded it on a single TCP stream. The analyzer opened each box, grouped by `(record type, tag)`, verified the expected multiplicities, and used the original ARE aggregation, OT/PXT decoding and garbled circuit evaluation. Public setup, garbled material and control messages used the direct client/evaluator sockets. The runner checks the printed output bits independently of the baseline evaluator’s `correct` flag. [Reproduction commands](README.md#reproduce-the-p3-loopback-integration)

Inputs were two-bit values `1, 2, 3, 0` repeated as needed. To test a known reference on the Gaussian-sum circuit, the harness supplied a fixed signed noise input of −1, +1 and −1 at N=2, 4 and 8 respectively. The reference was `clamp(sum(inputs) + noise, 0, 3N)`. Each case ran once with two shares per encoding and two OpenMP threads per client. An unbalanced partition assigns all wires and gates to client 0, so it exercises the input path only. [Six raw measurements](integration/results/gaussian-preflight.csv)

| Partition | Clients | Decoded = expected | Input / boundary records | Sealed payload per hop (bytes) | Launcher wall (s) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Balanced | 2 | 2 | 288 / 768 | 1,353,600 | 2.71 |
| Balanced | 4 | 7 | 448 / 2,176 | 3,106,560 | 6.12 |
| Balanced | 8 | 11 | 736 / 5,184 | 6,744,960 | 13.18 |
| Unbalanced | 2 | 2 | 288 / 0 | 570,240 | 1.11 |
| Unbalanced | 4 | 7 | 448 / 0 | 887,040 | 1.71 |
| Unbalanced | 8 | 11 | 736 / 0 | 1,457,280 | 2.77 |

In the eight-client balanced run, client ARE phases summed to **3.792 s**, client encryption to **0.602 s**, shuffler enqueue and permutation to **0.00255 s**, analyzer decryption to **0.318 s**, tag grouping and ARE aggregation to **7.112 s**, and ARE decoding and circuit evaluation to **1.267 s**. Aggregation, including deserialization and group validation, was the largest measured stage. Client times are sums of per-process wall intervals, with encryption and timed send calls removed from ARE phase totals. Shuffler timers exclude socket reads and writes. Launcher wall time includes process startup, table mapping, waiting, TCP transfer and shutdown; stage sums need not match it.

P3 counts actual application data on the loopback streams. At balanced N=8, the client-to-shuffler and shuffler-to-analyzer framed streams carried **6,768,672** and **6,768,644 bytes**, respectively. Each frame adds a native-endian four-byte length and each stream a four-byte terminator. Direct client-to-evaluator and evaluator-to-client traffic added **3,204** and **9,924 bytes**. These application counters exclude TCP/IP headers and retransmissions. A separate default-build two-client sequential-sum regression decoded the expected bits `110` with both original-mode binaries.

### Privacy limits and next decision

The shuffler has no analyzer private key and removes connection identity and message grouping from the outgoing stream. **Public ARE tags still permit sender inference.** Each input tag identifies a wire and byte, and the public partition maps the wire to its owning client exactly. A boundary tag identifies a consumer and a wire with a known producer. Its group combines contributions from those two parties. Removing per-record transport labels therefore does not establish sender unlinkability against the analyzer’s public side information.

The experiment assumes semi-honest, non-colluding processes on a trusted node. Sealed boxes protect individual share contents. The TCP channels lack TLS and authenticated key distribution, and observers of both hops can match identical ciphertexts. Two Split-and-Mix shares are a correctness parameter; their security requires a separate analysis. Fixed test noise establishes arithmetic correctness only. For shepherding, computational and transport feasibility are demonstrated at these sizes. A privacy claim still requires resolving tag/partition leakage, selecting and justifying share counts, and specifying confidential authenticated channels and deployment isolation. A performance claim beyond loopback requires repeated runs on the intended network and workload.
