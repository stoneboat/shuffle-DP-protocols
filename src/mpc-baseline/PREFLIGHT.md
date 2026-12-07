# Outsourced MPC preflight

**Use two-server Semi2k for the shepherding comparison.** The pilot exercised the defining client constraint in a running system. Each holder submitted one message to each server and disconnected before either MPC VM started. Both servers subsequently computed the authorized result with fresh cryptographic preprocessing. This establishes feasibility for an empirical comparison under a two-server non-collusion assumption. [Reproduction commands](README.md)

## Correctness and privacy

The timed grid used 4, 8, 16 and 32 clients, 4 or 8 selection candidates and 8-bit distinct inputs. In each of two client scheduling modes, all 36 benchmark trials matched their independent plaintext references. Five further live trials in each mode exercised the smallest-index tie (winner 1), a last-index win (3), general binary vectors with a tied maximum (0), all-equal bytes (noisy count −1) and all-unique bytes (2). These cover private addition, signed comparisons, equality, conditional selection and reconstruction. Each trial required exactly one printed `RESULT`. [Independent oracles](programs/reference.py) · [Checked releases](benchmark/csv/runs.csv)

The actual ARE Boolean circuits independently reproduced all 12 benchmark fixtures. Every selection index matched. With signed noise −2, the raw ARE distinct outputs were 256 at four clients and 258 at the other sizes. Restoring the first distinct value and decoding the unsigned noise byte gives application outputs 1 and 3, matching MPC. [ARE cross-check](benchmark/csv/are_check.csv)

The implementation assumes honest data holders and two semi-honest, non-colluding servers. Either server alone receives uniformly masked client values, public client IDs and dimensions, and the final result. Both servers learn the authorized release. A trusted harness supplied synthetic rows under one OS account. Independently administered machines and previously provisioned confidential authenticated client channels are deployment assumptions. VM protocol traffic uses MP-SPDZ's encrypted-channel option. [Client implementation](client/README.md)

The fixed public offsets exercise release arithmetic. For distinct counting, anyone who sees the answer can add 2 and recover the true count. **The measured runs provide no differential privacy guarantee.** A full comparison requires secret, correctly calibrated noise sampling and accounting for its cost and finite-precision behavior. [Mechanisms and test offsets](README.md#mechanisms-and-inputs)

## Measurements

One RHEL 9.8 PACE node, Intel Xeon Gold 6226 (2.70 GHz), Python 3.9.25, two fresh CPU-only VMs per trial. The direct timing grid shared cores 12–17. Native build and separate-phase checks used cores 18–23. Times below are medians of three repetitions. Holder CPU columns give the median of the per-trial average and maximum across clients. Server phase and reveal times use the slower party independently for each metric. Peak RSS is the median of the larger VM's process high-water mark. [Per-holder rows](benchmark/csv/clients.csv) · [Per-server rows](benchmark/csv/servers.csv)

| Workload | Clients | Candidates | Holder CPU avg / max (µs) | Prep (ms) | Online (ms) | Reveal (µs) | Serial end to end (s) | Ready to exit (ms) | Peak VM (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Selection | 4 | 4 | 17.3 / 18.2 | 8.85 | 5.14 | 63 | 0.427 | 76.0 | 18.2 |
| Selection | 4 | 8 | 18.1 / 18.6 | 9.39 | 6.34 | 60 | 0.426 | 78.2 | 19.0 |
| Distinct | 4 | — | 15.2 / 16.0 | 8.92 | 4.79 | 65 | 0.425 | 76.0 | 18.3 |
| Selection | 8 | 4 | 17.0 / 18.2 | 8.85 | 5.19 | 129 | 0.713 | 83.9 | 17.9 |
| Selection | 8 | 8 | 17.9 / 18.4 | 9.45 | 6.48 | 59 | 0.718 | 85.3 | 18.8 |
| Distinct | 8 | — | 15.5 / 16.8 | 10.52 | 5.94 | 56 | 0.708 | 85.9 | 19.9 |
| Selection | 16 | 4 | 16.7 / 18.2 | 8.83 | 5.13 | 65 | 1.281 | 95.2 | 18.4 |
| Selection | 16 | 8 | 18.3 / 18.9 | 9.47 | 6.46 | 66 | 1.285 | 94.1 | 18.8 |
| Distinct | 16 | — | 15.3 / 16.5 | 17.58 | 7.20 | 54 | 1.295 | 110.5 | 27.1 |
| Selection | 32 | 4 | 16.6 / 17.9 | 8.86 | 5.30 | 60 | 2.421 | 118.6 | 18.2 |
| Selection | 32 | 8 | 18.0 / 19.2 | 9.42 | 6.47 | 60 | 2.420 | 119.9 | 19.0 |
| Distinct | 32 | — | 15.0 / 15.7 | 34.80 | 9.10 | 55 | 2.449 | 150.6 | 29.1 |

Serial end to end runs from starting local input collection through both VM exits. It includes serial launches of independent Python holders, share staging, VM startup, live preprocessing and opening the result. At eight clients and eight candidates, ingress took 651 ms and the cold server pair took 68 ms. The final reveal timer surrounds the authorized opening inside online execution. Compilation, certificate generation and oracle checking fall outside end to end. The VM's own setup timer was about 39 ms on the grid. [Raw timers](benchmark/csv/runs.csv)

Ready to exit was measured independently. All holders first loaded their own inputs and waited on a local harness gate. The timed interval begins when that gate releases them together and ends when both cold VMs exit. It includes sharing, submission, collector and holder shutdown, both servers' startup, preprocessing and the final opening. The gate carries no protocol messages. At eight clients, this interval was 85 ms for eight-candidate selection and 86 ms for distinct counting. [Synchronized runs](benchmark/csv/ready/runs.csv)

### Communication and server interaction

Each holder sent **72 bytes** for four-candidate selection, **136 bytes** for eight candidates and **24 bytes** for distinct counting, across both servers. These are observed application sends. The analytical frame size is `2 × (4 + 8w)` bytes for row width `w`, including a four-byte holder ID in each message. The benchmark uses Unix datagrams on the client links. [Measured client bytes](benchmark/csv/clients.csv)

| Workload | Clients | VM prep / online (decimal MB, both parties) | Prep / online communication rounds¹ | TCP stream bytes, both directions² |
| --- | ---: | ---: | ---: | ---: |
| Selection, 4 candidates | 4–32 | 0.0962 / 0.0404 | 10 / 44 | 176,104 |
| Selection, 8 candidates | 4–32 | 0.2068 / 0.0617 | 10 / 64 | 310,780 |
| Distinct | 4 | 0.1075 / 0.0407 | 10 / 32 | 186,848 |
| Distinct | 8 | 0.4623 / 0.0659 | 10 / 46 | 569,810 |
| Distinct | 16 | 1.9650 / 0.1094 | 10 / 58 | 2,120,984 |
| Distinct | 32 | 8.1749 / 0.2318 | 25 / 70 | 8,470,482 |

¹ Single-worker, live preprocessing with batch setting 1,000. MP-SPDZ attributes non-idle worker costs to online execution and preprocessing, removing timed preprocessing nested inside the online path. MB sum reported outgoing volume across the two parties. Rounds take the larger per-party count of VM communication events. They approximate protocol interaction and do not measure network RTTs. Worker initialization and transport framing fall outside the phase byte counters. [Phase accounting](https://github.com/data61/MP-SPDZ/blob/v0.4.4/Processor/ThreadQueue.cpp#L107-L114) · [Native counters](benchmark/csv/servers.csv)

² A separate pass forwarded inter-party streams through byte-counting TCP proxies and checked the result on all 12 configurations. Totals include setup, TLS and application framing and exclude self-connections, TCP/IP headers and retransmissions. The direct latency runs used ordinary loopback connections. At fixed candidate width, selection's only interactive comparisons are over candidate totals. Semi2k also expands input masks locally after exchanging setup seeds. Distinct's pairwise comparisons grow quadratically. [Transport measurements](benchmark/csv/transport.csv) · [Semi2k input protocol](https://github.com/data61/MP-SPDZ/blob/v0.4.4/Protocols/SemiInput.hpp)

### Independent offline validation

A native build ran `semi2k-offline.x` to completion before any holders submitted data. Fresh `semi2k-party.x -F` processes then consumed the saved material and produced the correct answers. At four clients and batch setting 64, selection (four candidates) consumed 36 triples and 27 bits per server, taking **113 ms offline / 97 ms online** including process startup. Distinct consumed 42 triples and 48 bits, taking **92 ms / 94 ms**. These are single cold measurements with a different build and batch size. The pinned protocol uses real base OTs and OT-generated material. [File sizes, consumption and timings](benchmark/csv/file_preprocessing.csv) · [Upstream OT setup](https://github.com/data61/MP-SPDZ/blob/v0.4.4/OT/OTTripleSetup.h) · [Semi2k preprocessing](https://github.com/data61/MP-SPDZ/blob/v0.4.4/Protocols/SemiPrep.hpp)

## Scope of the shepherding commitment

The empirical comparison is feasible at these sizes. For the paper, run independently hosted servers with measured link latency and bandwidth, align data distributions, output conventions, DP parameters and noise generation across ARE, MPC and FHE, and report cold and amortized preprocessing alongside client costs. Before extrapolating distinct counting to the paper's larger populations, benchmark an oblivious sort-and-count or domain-based implementation against the quadratic preflight program. The FHE preflight used different fixed fixtures and timing boundaries. A cross-backend speed ratio requires a common measurement protocol. The two-server trust assumption should accompany any performance comparison.
