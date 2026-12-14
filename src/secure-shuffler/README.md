# Secure shuffler

Clients and the analyzer share a fresh AEGIS-128L key per run. The shuffler (`relay`) receives the encrypted shares, discards sender metadata, shuffles the full batch once and forwards it to the analyzer. A 42-byte mask share becomes 90 bytes with the random nonce and tag. The TCP benchmark adds framing.

The protocol assumes honest clients, trusted key delivery and no collusion between the shuffler and the analyzer. The shuffler sees connections, timing and sizes. The shared key does not authenticate a particular client.

## Test

Install libsodium 1.0.19+ with pkg-config support and run `make test` in this directory. The [network ARE benchmark](../are-protocol-network) builds the relay and measures the shuffler as part of every run. Use `online.csv` for encrypted record counts, ingress CPU time, permutation and forwarding elapsed times, decryption time at the analyzer and bytes per link.
