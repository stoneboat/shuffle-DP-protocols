#!/usr/bin/env bash
# Build the two Semi2k drivers with genuine OT preprocessing on x86-64 Linux.
# PACE example: module load gcc/12.3.0 boost/1.82.0-atomic
set -euo pipefail
if [[ $# != 1 ]]; then
    echo "Usage: $0 NEW_BUILD_DIRECTORY" >&2
    exit 2
fi
jobs=${MPC_BUILD_JOBS:-6}
if ! [[ "$jobs" =~ ^([1-9]|1[0-2])$ ]]; then
    echo 'MPC_BUILD_JOBS must be an integer from 1 to 12' >&2
    exit 2
fi
pinned=113c4e47dd94bca9ecab029d2f0abe649bea5c52
destination=$(realpath -m -- "$1")
if [[ -e "$destination" ]]; then
    echo "Choose a new build directory. This path already exists: $destination" >&2
    exit 1
fi
git clone --depth 1 --branch v0.4.4 https://github.com/data61/MP-SPDZ.git "$destination"
cd "$destination"
[[ "$(git rev-parse HEAD)" == "$pinned" ]]
git submodule update --init --recursive --depth 1 deps/libOTe2 deps/SimpleOT deps/SimplestOT_C

# PACE provides Boost, GMP and OpenSSL headers. Install sodium locally.
prefix="$destination/local"
deps_dir=$(mktemp -d)
trap 'rm -rf -- "$deps_dir"' EXIT
curl --fail --location --retry 2 \
    https://download.libsodium.org/libsodium/releases/libsodium-1.0.20.tar.gz \
    -o "$deps_dir/sodium.tar.gz"
(
    cd "$deps_dir"
    echo 'ebb65ef6ca439333c2bb41a0c1990587288da07f6c7fd07cb3a18cc18d30ce19  sodium.tar.gz' | sha256sum --check --status
    tar -xzf sodium.tar.gz
    cd libsodium-1.0.20
    ./configure --prefix="$prefix"
    make -j"$jobs"
    make install
)
export CMAKE_PREFIX_PATH="$prefix${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
export CPATH="$prefix/include${CPATH:+:$CPATH}"
export LIBRARY_PATH="$prefix/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
export LD_LIBRARY_PATH="$prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cat > CONFIG.mine <<'CONFIG'
CXX = g++
GDEBUG =
ERROR =
OPTIM = -O2
MY_CFLAGS += -DFEWER_RINGS -DFEWER_PRIMES
CONFIG

# Link only library targets. libOTe's install rules also require three
# static test libraries, but its demonstration executables are unnecessary.
ot_dir=deps/libOTe2
ot_build="$ot_dir/out/build/linux"
cmake -S "$ot_dir" -B "$ot_build" -DCMAKE_CXX_COMPILER=g++ \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
    -DENABLE_SOFTSPOKEN_OT=ON -DENABLE_SILENTOT=ON -DENABLE_PORTABLE_AES=ON \
    -DENABLE_AVX=ON -DENABLE_SSE=ON -DFETCH_COPROTO=ON -DFETCH_AUTO=ON \
    -DSUDO_FETCH=OFF -DPARALLEL_FETCH="$jobs" -DMACORO_TESTS=OFF
cmake --build "$ot_build" --parallel "$jobs" --target libOTe_Tests tests_cryptoTools coproto_tests
cmake --install "$ot_build"
make -j"$jobs" semi2k-offline.x semi2k-party.x
echo "Built Semi2k for 64-bit rings in $destination"
