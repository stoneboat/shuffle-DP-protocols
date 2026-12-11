#!/usr/bin/env bash
# Build the pinned libsodium release used by the ARE and MPC benchmarks on Linux.
set -euo pipefail
if [[ $# != 1 ]]; then
    echo "Usage: bash scripts/install_libsodium.sh INSTALL_PREFIX" >&2
    exit 2
fi
prefix=$(realpath -m -- "$1")
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
curl --fail --location --retry 2 \
    https://download.libsodium.org/libsodium/releases/libsodium-1.0.20.tar.gz -o sodium.tar.gz
echo 'ebb65ef6ca439333c2bb41a0c1990587288da07f6c7fd07cb3a18cc18d30ce19  sodium.tar.gz' | sha256sum --check --status
tar -xzf sodium.tar.gz
cd libsodium-1.0.20
./configure --prefix="$prefix"
make -j"${SODIUM_BUILD_JOBS:-4}"
make install
