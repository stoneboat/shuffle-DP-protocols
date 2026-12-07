# Standalone encrypted shuffler

Each client seals one message at a time to the analyzer’s public key. The shuffler buffers the opaque records from all clients, discards sender metadata, and returns a single permuted batch. The analyzer opens each record. All three roles run in one process for this correctness prototype. The interface follows the intermediary described by Gascón et al. and the separation of encoder, shuffler and analyzer in Cobalt. The paper’s secure aggregation and PIR protocols are separate from this transport architecture. [Gascón et al., CCS 2024, introduction](https://eprint.iacr.org/2024/870) · [Cobalt architecture](https://fuchsia.googlesource.com/cobalt/+/1c50159099b244f624f7558dbd70683d2f4f3911/README.md)

## Build and test

Use a C++17 compiler, GNU Make, `pkg-config`, and libsodium development headers and library (tested with 1.0.18). From the repository root:

```bash
cd src/secure-shuffler
# On PACE, expose the installed headers and linker metadata in this shell.
export PKG_CONFIG_PATH=/usr/local/pace-apps/manual/packages/anaconda3/2023.03/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
pkg-config --modversion libsodium
make test
```

On a system where `pkg-config` already finds libsodium, omit the `export` line. `make` builds `bin/test`. `make test` also runs it and exits nonzero on a failed check. Both commands work independently of the ARE directories, notebooks, and data.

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

- `crypto.h` defines `Client` and `Analyzer`. Each analyzer generates a key pair with `crypto_box_keypair`. Only its public key is exported. Each `encrypt` call uses `crypto_box_seal` with a fresh ephemeral key. `decrypt` calls `crypto_box_seal_open` and throws `std::invalid_argument` for a malformed box, a failed integrity check, or a recipient-key mismatch. The analyzer wipes its secret key on destruction.
- A plaintext is an arbitrary byte string, including the empty string. A sealed box consists of a 32-byte ephemeral X25519 public key, a 16-byte Poly1305 tag, and the XSalsa20-encrypted payload. The overhead is exactly 48 bytes. Libsodium derives the nonce from the ephemeral and recipient public keys. The caller supplies one complete box per record. [Libsodium sealed boxes](https://doc.libsodium.org/public-key_cryptography/sealed_boxes)
- `shuffler.h` accepts one ciphertext and optional ingress metadata per `submit`. It stores only the ciphertext, without a sender field or a per-client sub-batch. `flush()` empties the queue and transfers a flat vector to the caller for delivery. Fisher–Yates selects each swap index with libsodium’s unbiased `randombytes_uniform` over the remaining records. The 32-bit sampler supports at most `UINT32_MAX` records per batch, subject to available memory. Empty and singleton batches are valid. Any ordering, including the input ordering, is a possible outcome. [Libsodium random data](https://doc.libsodium.org/generating_random_data)

## Trust and observable metadata

Clients must receive the authentic analyzer public key. The model assumes an honest shuffler that mixes the full batch, discards sender associations, and does not collude with the analyzer. The analyzer controls the private key. C++ role separation in one address space exercises the interfaces only. Deployment would require separate trust domains.

The shuffler can observe arrivals, sender information at ingress, lengths, and batch size. The analyzer sees record lengths and plaintexts, which may themselves identify a sender. Unpadded lengths, timing, small batches, and logs can reveal links. Anyone observing the ciphertext bytes on both sides can match them exactly. Sealed boxes detect modifications to individual messages. Anyone with the public key can submit a new valid record, and a dishonest relay could insert, drop or replay complete boxes. P1 supplies neither sender authentication nor verifiable delivery. The shuffle alone gives no differential privacy guarantee.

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
