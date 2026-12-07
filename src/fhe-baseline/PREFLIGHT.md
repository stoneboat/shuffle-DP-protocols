# FHE feasibility preflight

**Proceed with TFHE-rs as a small-configuration CPU baseline.** All nine encrypted outputs agreed with both the plaintext references and the corresponding ARE circuit semantics. On 12 cores, the most expensive 8-client case took 4.23 s to evaluate. At 16 clients, distinct elements took 13.81 s. That workload compares every pair, so these timings support the measured sizes and do not establish feasibility at the paper's largest sizes.

## Measurements

One optimized run per configuration on a PACE Intel Xeon Gold 6226, 2.70 GHz, RHEL 9.8, cores 0–11 of 24. Rust 1.91.1, TFHE-rs 1.4.3, CPU integer feature. The required grid shared one key setup. The optional 16-client grid used fresh keys in a second process. All timings below are wall-clock seconds in the local process. Each output column lists results at **4 / 8 / 16 clients**, in that order.

| Workload | Evaluation, s (4 / 8 / 16) | Total online, s (4 / 8 / 16) | Decrypted outputs (4 / 8 / 16) | Upload per client | Final ciphertext |
|---|---:|---:|---:|---:|---:|
| Selection, 4 candidates | 1.658 / 2.114 / 2.435 | 1.662 / 2.121 / 2.450 | 2 / 2 / 2 | 16,508 B | 65,880 B |
| Selection, 8 candidates | 3.466 / 4.229 / 4.507 | 3.470 / 4.237 / 4.522 | 2 / 7 / 7 | 16,540 B | 65,880 B |
| Distinct, 8-bit values | 0.863 / 3.433 / 13.814 | 0.866 / 3.440 / 13.829 | −1 / 1 / 5 | 16,504 B | 131,736 B |

Setup took 1.698 s and 1.704 s across the two processes. Generating the compressed evaluation key accounted for 1.310–1.313 s. The serialized compressed compact public key occupied 16,512 B and the compressed evaluation key occupied 30,212,391 B (28.81 MiB). The process peak including setup was 258.3 MiB for the required grid and 257.9 MiB for the extension. Mean client encryption and serialization ranged from 0.922 to 0.960 ms per case, with a maximum individual client time of 1.010 ms. Deserialization and decryption of the single output took 0.039–0.074 ms. Serialized byte counts measure payloads. There was no network transport. [Required measurements](benchmark/csv/preflight.csv) · [Setup](benchmark/csv/setup.csv) · [16-client measurements](benchmark/csv/optional16/preflight.csv) · [16-client setup](benchmark/csv/optional16/setup.csv) · [Figure](benchmark/fig/preflight.png)

## Correctness and scope

Each client encrypts once under a common compact public key. The evaluator expands packed ciphertexts and returns only one encrypted index or noisy count. It receives the evaluation key and fixed noise. The key holder generates the keys and decrypts the final result. The test harness generates fixtures and independently computes expected outputs. It uses one process and assumes honest code and inputs.

The two plaintext reference tests cover tie handling, scores crossing 255, signed noise and byte endpoints. Both benchmark processes also ran an encrypted addition/equality/comparison/mux check and ciphertext serialization round trip. As an independent check, we built the actual ARE selection and sort-based distinct circuits at N = 4, 8 and 16 and evaluated the same fixture bits with ARE's `boolEvalAllWires`. All six selection indices matched exactly. For distinct, the raw ARE values were 254, 256 and 260. ARE counts changes after sorting, omitting the first element, and adds an unsigned eight-bit encoding of −4. Restoring the first element and subtracting 256 gives the signed application outputs −1, 1 and 5. [ARE clear evaluator](../are-protocol/gc_protocol.h) · [Input and noise definitions](README.md#roles-and-workload-definitions)

## Security and remaining work

The parameters target 128-bit security and give a per-bootstrap failure estimate of 2^−129.581. Fixed public noise makes these deterministic correctness experiments. A DP release requires fresh appropriately distributed noise, protection against disclosure or subtraction of that noise, and a privacy analysis of the rounded and clipped mechanisms. The evaluation-key-based computation keeps ordinary plaintext inputs out of the evaluator interface. A shared address space is only a model of that role separation. [Parameters and timing definitions](README.md#parameters-and-measurements)

A secret-key holder who receives an evaluated ciphertext may see information in its distribution beyond the final plaintext. The benchmark performs ordinary decryption and implements no output sanitization. TFHE-rs documents input re-randomization for a different security goal. Its threshold-decryption example uses noise squashing to make room for a subsequent flooding step. A full comparison that claims privacy against the recipient needs a release protocol justified for that adversary, costed together with noise generation and any transport. Published TFHE ciphertext sanitization is one candidate to assess separately. [TFHE-rs re-randomization](https://docs.zama.org/tfhe-rs/fhe-computation/advanced-features/rerand) · [TFHE-rs noise squashing](https://docs.zama.org/tfhe-rs/fhe-computation/advanced-features/noise-squashing) · [Hwang et al., TFHE ciphertext sanitization](https://eprint.iacr.org/2025/216)

For the full shepherding evaluation, match the noise source and output convention across implementations, repeat configurations to measure variability, and evaluate a sorting-based distinct algorithm before extrapolating beyond 16 clients. The present results support a computational comparison at small sizes. They establish neither deployment security nor a speed ratio against Balanced ARE. [Build and reproduction commands](README.md)
