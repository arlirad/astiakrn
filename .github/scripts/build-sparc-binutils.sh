#!/usr/bin/env bash
set -Eeuo pipefail

prefix="${1:?usage: $0 <install-prefix>}"
version="${BINUTILS_VERSION:-2.47}"
temp_root="${RUNNER_TEMP:-${TMPDIR:-/tmp}}"
archive="${temp_root}/binutils-${version}.tar.xz"
source_dir="${temp_root}/binutils-${version}"
build_dir="${temp_root}/binutils-${version}-build"
url="https://ftp.gnu.org/gnu/binutils/binutils-${version}.tar.xz"

if [[ -x "${prefix}/bin/sparc-elf-as" && -x "${prefix}/bin/sparc-elf-ld" ]]; then
    exit 0
fi

mkdir -p "$temp_root"
rm -rf "$source_dir" "$build_dir"
mkdir -p "$prefix"
curl --fail --location --retry 5 --silent --show-error \
    --output "$archive" "$url"
tar -xJf "$archive" -C "$temp_root"
mkdir "$build_dir"

(
    cd "$build_dir"
    "${source_dir}/configure" \
        --target=sparc-elf \
        --prefix="$prefix" \
        --disable-nls \
        --disable-werror \
        --disable-gdb \
        --disable-gdbserver \
        --disable-sim
    make -j"$(nproc)"
    make install
)
