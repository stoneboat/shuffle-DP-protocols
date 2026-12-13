# Secure shuffler

Clients and the evaluator share a fresh AEGIS-128L key per run. The relay receives opaque records, discards sender metadata, shuffles the full batch once and forwards it. A 42-byte mask share becomes 90 bytes with the random nonce and tag. The TCP benchmark adds framing.

The protocol assumes honest clients, trusted key delivery and no collusion between relay and evaluator. The relay sees connections, timing and sizes. The shared key does not authenticate a particular client.

## Test

Install libsodium 1.0.19+ with pkg-config support and run `make test` in this directory. The [network ARE benchmark](../are-protocol-network) builds the relay and measures the shuffler as part of every run. Use `online.csv` for encrypted record counts, ingress CPU time, permutation and forwarding elapsed times, evaluator decryption and bytes per link.
