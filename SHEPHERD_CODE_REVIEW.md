# Paper and benchmark checks

Scope covers the supplied draft, rebuttal and revision plan. The program checks the released answers against common synthetic inputs. These checks establish functional agreement on the tested cases. They cannot establish a security theorem or the privacy of a sampler.

## Figure 4 and the partitioning claim

[Figure 4](src/are-protocol-network/benchmark/figure4.pdf) uses the [public counts](src/are-protocol-network/benchmark/figure4.csv) at 8, 16, 32, 64 and 128 clients. Each point is the largest number of incoming wires at one partition. A wire used several times inside the same consumer counts once. A wire crossing to two different consumers counts twice across those consumers. Primary inputs have their own transfers.

The [generator](src/are-protocol-network/figure4.py) calls the same builders and partitioner as the benchmark. All 20 min-max counts matched the maximum of the individual client counts from the previous whole-label sweep. The earlier plot used different circuits. At 128 clients the min-max count for distinct changed from 292 to 42 and LCB from 3,518 to 124. Rerun the generator after any change to circuit structure, fanout preprocessing, cuts or input routing. Timing, encryption and hardware changes alone do not affect the figure.

Suggested wording for §6.3

> Across the 20 circuit and client-count combinations, min-max boundary achieved the smallest maximum incoming boundary count in 11 cases and tied for the smallest in seven. Non-XOR balancing did better for Gaussian sum at 32 clients (22 versus 23) and LCB at 64 clients (109 versus 118).

The [heuristic](src/are-protocol-network/partition.h) starts from a min-cut or topological split and makes up to six passes over candidate cuts. It scores provisional ownership of inputs before routing primary inputs separately. The final counts can therefore differ from the search objective. The 20% search window does not enforce a hard gate cap. Avoid describing the split as optimal or Non-XOR as consistently poor.

**Fanout needs a decision before the paper runs.** The rebuttal states that the compiler enforces a fanout bound. The current builders do not apply a general fanout reduction pass. At 128 clients the largest selection gate fanout was 87 consuming gates, or 19 excluding constant wires. One primary input in byte presence fed 129 gates. Use the measured circuits as built and distinguish the theoretical preprocessing assumption, or implement the required preprocessing before rerunning both circuit statistics and timings. Record the specific bound if claiming it was enforced.

## Revision 1 · Secure shuffle

The architecture follows the non-colluding roles discussed by [Gascón et al.](https://eprint.iacr.org/2024/870) and [Cobalt](https://fuchsia.googlesource.com/cobalt/+/1c50159099b244f624f7558dbd70683d2f4f3911/README.md). This repository uses its own C++ implementation. Cite the architectural inspiration and describe the actual key distribution.

* The trusted [launcher](src/are-protocol-network/multinode.py) supplies a fresh 16-byte session key to all honest clients and the evaluator. The relay gets no key. An AEGIS-128L record contains a 42-byte share, 16-byte random nonce and 32-byte tag. Each link adds a four-byte length per record and a four-byte stream terminator. The relay pools the records from every reader before one global shuffle.
* The relay sees senders and sizes at ingress. The evaluator sees the direct client connections, garbled tables and masked encodings, plus the shuffled records. The shared key does not authenticate individual clients. The deployment assumes private key delivery, no relay–evaluator collusion, no malicious clients and no external observer linking the two hops. Shared user accounts and benchmark files do not enforce isolation.
* Every ARE run records client encryption CPU time, relay ingress CPU time, permutation and forwarding time, evaluator decryption, aggregation, decoding and circuit evaluation. The [notebook](src/are-protocol-network/visualize_network.ipynb) orders these observations by encrypted record count and shows both links. Report the direct upload too. The total counts application bytes on all three links once, excluding TCP/IP overhead.
* **Scope change from Revision 1.2.** These measurements come from integrated workloads. Circuit, client count and message count vary together. The standalone benchmark was removed. Describe the results as a breakdown within the end-to-end experiment. An independent sweep controlling message count is still outside this evidence.

## Revision 2 · One client submission

The four common workloads exceed the two proposed. Use the same fixtures, dimensions, precision and outputs. Every client can leave after uploading. Distinguish client computation, client upload, server work, total traffic and elapsed time.

| System | Client measurement | Server and elapsed measurement |
| --- | --- | --- |
| ARE | Process CPU for input preparation, garbling, encoding, sharing and encryption. Timed socket writes are deducted. Use the mean balanced and maximum unbalanced for each metric. | Multi-node TCP, one CPU per client and up to 24 threads per dedicated server. Concurrent receivers, one relay batch, then ordered circuit evaluation. Online time runs from the controller release to decoded output, including signal propagation and waits. Connections and setup are outside it. |
| [Semi2k](src/mpc-baseline) | CPU time to generate two additive shares and format the two packets. One packet per server. | Two semi-honest non-colluding MP-SPDZ servers share one 12-CPU allocation with the harness. Release to exit includes local collection, private file staging, VM startup and live preprocessing. VM online time alone excludes preprocessing. LAN and WAN target 0.1 and 100 ms RTT only between servers. Report measured echo RTT. |
| [TFHE](src/fhe-baseline) | Elapsed time for compact encryption and serialization. Clients run serially in one process. | One evaluator and one designated keyholder, co-located, up to 12 threads. Online time includes the serial client loop, evaluation and decryption. Serialized bytes exclude key setup. There is no simulated network or threshold release. |

Do not add overlapping phases. Keep the MPC latency study separate. These deployments support a cost breakdown and a comparison of trust and interaction. They do not establish a hardware-matched ranking. ARE avoids interactive server computation after the shuffle and distributes garbling, while introducing large uploads. A lower balanced mean than the unbalanced maximum measures relief for the busiest client. It does not establish that every client benefits or that total work falls.

### Choice of distinct circuit

Previous single-node Phoenix sweep at 1,024 clients. Each entry shows bitonic sort → byte presence. Decimal units. ARE client values here use the earlier elapsed timers. Do not combine those timings with the new CPU measurements.

| Protocol | Mean client time | Mean upload | Online elapsed | Total communication |
| --- | ---: | ---: | ---: | ---: |
| Balanced ARE | 10.11 → 4.00 s | 114.31 → 21.20 MB | 4,698 → 766 s | 233.12 → 43.20 GB |
| Semi2k | 32.05 → 32.84 µs | 24.02 → 24.02 B | 4.11 → 3.44 s | ≈788 → 594 MB |
| TFHE | 0.949 → 0.921 ms | 16,504 → 16,504 B | 7,295 → 3,724 s | 17.03 → 17.03 MB |

MPC totals include client uploads plus the VM-reported global traffic. TFHE totals include uploads and serialized output. The server-side method leaves the MPC and TFHE client inputs unchanged. Small client timing differences from a single trial are inconclusive. Byte presence was faster end to end from 16 clients for balanced ARE, 256 for MPC and 128 for TFHE in this grid. At 8 clients bitonic was faster for all three. Byte presence is the common default for the full range. The comparison is specific to an eight-bit domain.

## Revision 3 · Protocol and noise

* **Algorithms 1 and 2.** The [consumer](src/are-protocol-network/client.cpp) contributes a fresh XOR mask and two masked label orderings. The producer selects by its zero label's low bit and contributes hashes ordered by low bit. Each crossing has a wire and consumer index. The [evaluator](src/are-protocol-network/evaluator.cpp) translates active labels and receives decoding bits only for the final global wires. Current NOT gates repeat the same input in both stored slots. There was no observed discrepancy requiring a change.
* **Whole-label OT.** Replace the discrete-log table description in §6.1 and Appendix E. Two [Rabin encodings](src/are-protocol-network/whole_label.h) carry random group secrets in randomly ordered slots. A domain-separated BLAKE2b hash of the group element, length, crossing tag and slot masks a 16-byte label or a 32-byte label pair with a 16-byte check suffix. The decoder requires exactly one match. Document the random-oracle assumption and account for false matches over all transfers.
* **Sparse encoding.** The public partition and ownership fix which coordinates a client sends, independent of private bit values. The [implementation](src/are-protocol-network/masked_aggregation.h) sends masked BN254 encodings directly and shuffles shares of six scalar masks per encoding pair, plus an XOR mask for boundaries. Explain why the direct messages and shuffled masks implement the intended aggregate view. The experiment fixes 184 shares per mask. This review did not derive a statistical bound for the largest circuit, prove this optimization or verify the revised simulator in Theorem 4.4.
* **Fixtures.** The [generator](scripts/fixtures/comparison.py) supplies the same synthetic data and noise to every system. Input generation and sampling are excluded from the timings. Client 0 holds the noise for Gaussian sum, distinct and selection. Each LCB client holds one round of node noise. Anyone who sees the raw fixtures or learns the noise affecting a release is outside the intended privacy guarantee. The benchmark does not implement private live sampling on separate devices.

The [samplers](scripts/fixtures/noise.py) use ε = 1. The following release definitions need to appear in §6.4 and Appendix I.

| Workload | Implemented release and qualification |
| --- | --- |
| Gaussian sum | One integer discrete Gaussian sample with Δ = 255 and σ = ceil(Δ √(1 + 2.8 ceil(log₂ N))) for the δ = 1/N² target. This differs from the continuous calibration in the rebuttal. Bounding the sample at ±NΔ gives the same released value after clipping the noisy sum to [0,NΔ]. State the discrete calibration argument with the [CKS sampler](https://arxiv.org/abs/2004.00010). |
| LCB | For a replacement of one complete unsigned byte row, the vector of Fenwick nodes has L1 sensitivity at most bit_length(T) × (d + d²) × 255. At T = 1024 and d = 2 the discrete Laplace scale is 16,830. Signed modular arithmetic uses 22 bits there. The evaluator converts noisy nodes into all noisy prefixes. The transform is invertible modulo the word size. This experiment releases running statistics together, without implementing an adaptive action policy. |
| Distinct | Count present bytes and add signed eight-bit rounded, saturated floating-point Laplace noise. ARE restores the public +1 during final decoding. |
| Selection | Each row is one vote. Add shifted, rounded and saturated eight-bit floating-point Gumbel samples with scale 2 to the scores, returning the first maximum. |

For distinct and selection, bounded support and floating-point sampling preclude simply claiming the ideal pure-DP guarantee. For example, a gap above 255 cannot be overturned by these selection offsets. State the limitation explicitly or change the mechanisms and rerun the affected cases.
