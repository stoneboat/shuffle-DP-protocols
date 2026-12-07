#!/usr/bin/env bash
# Install the pinned upstream compiler and just the Linux-adx Semi2k executable.
set -euo pipefail
if [[ $# != 1 ]]; then
    echo "Usage: $0 INSTALL_DIRECTORY" >&2
    exit 2
fi
release=0.4.4
archive_digest=73d6473526101b4433999fc4f7521fdfdc53ddf018e5f64480518d6293f62760
binary_digest=e464756175c82665eff519a1113175fed1af7118bac8a317e57845730ae31b40
destination=$(realpath -m -- "$1")
if [[ -e "$destination" ]]; then
    if [[ -x "$destination/semi2k-party.x" && -f "$destination/compile.py" ]] &&
        (cd "$destination" && echo "$binary_digest  semi2k-party.x" | sha256sum --status -c -); then
        echo "MP-SPDZ $release is installed in $destination"
        exit 0
    fi
    echo "Choose a new install directory. This path already exists: $destination" >&2
    exit 1
fi
if [[ $(uname -sm) != 'Linux x86_64' ]]; then
    echo 'The pinned release executable requires x86-64 Linux.' >&2
    exit 1
fi
for feature in aes avx2 bmi2 adx pclmulqdq sse4_1; do
    if ! grep -qw "$feature" /proc/cpuinfo; then
        echo "The Linux-adx release requires CPU feature $feature" >&2
        exit 1
    fi
done
mkdir -p -- "$(dirname -- "$destination")"
staging=$(mktemp -d -- "$(dirname -- "$destination")/.mpspdz-install.XXXXXX")
trap 'rm -rf -- "$staging"' EXIT
archive="$staging/release.tar.xz"
upstream="https://github.com/data61/MP-SPDZ/releases/download/v$release/mp-spdz-$release.tar.xz"
curl --fail --location --retry 2 "$upstream" -o "$archive"
echo "$archive_digest  $archive" | sha256sum --check --status
mkdir "$staging/install"
prefix="mp-spdz-$release"
tar -xJf "$archive" --directory="$staging/install" --strip-components=1 \
    "$prefix/Compiler" "$prefix/compile.py" "$prefix/License.txt" \
    "$prefix/Scripts/setup-ssl.sh" "$prefix/bin/Linux-adx/semi2k-party.x" \
    --wildcards "$prefix/bin/*-license.txt"
(
    cd "$staging/install"
    mv bin/Linux-adx/semi2k-party.x .
    echo "$binary_digest  semi2k-party.x" | sha256sum --check --status
    mkdir -p Programs/{Source,Bytecode,Schedules,Functions,Public-Input}
)
mv -T -- "$staging/install" "$destination"
echo "Installed MP-SPDZ $release in $destination"
