#!/bin/sh
set -eu

tool=${1:?read-write VFS tool path required}
sparse_tool=${2:?sparse image tool path required}
work=${3:-${EXT4_META_BG_DIR:-${TMPDIR:-/tmp}/astia-ext4-meta-bg}}

rm -rf "${work}"
mkdir -p "${work}"

root=$(mktemp -d)
fallback=""
sparse_img=""
cleanup() {
    rm -rf "$root"

    if [ -n "${fallback}" ]; then
        rm -f "${sparse_img}"
    fi
}
trap cleanup EXIT

mkdir -p "$root/etc" "$root/dir"
printf 'read-only ext4 fixture\n' >"$root/etc/known.txt"
printf 'nested\n' >"$root/dir/nested.txt"

launcher=${EXT4_META_BG_VFS_LAUNCHER:-}
if [ -z "$launcher" ] && command -v setarch >/dev/null 2>&1; then
    launcher='setarch -R'
fi

run_tool() {
    if [ -n "$launcher" ]; then
        # shellcheck disable=SC2086
        ${launcher} "$@"
    else
        "$@"
    fi
}

check_fsck() {
    image=$1
    log=$2
    status=0

    e2fsck -fn "$image" >"$log" 2>&1 || status=$?
    cat "$log"

    pass5=$(sed -n 's/^Pass 5:.*/&/p' "$log" | tail -1)
    printf 'e2fsck -fn %s: exit %s; %s\n' "$image" "$status" "$pass5"

    if [ "$status" -ne 0 ]; then
        echo "e2fsck reported errors on ${image}" >&2
        exit 1
    fi

    if [ -z "$pass5" ]; then
        echo "e2fsck output for ${image} has no Pass 5 line" >&2
        exit 1
    fi
}

check_meta_bg_header() {
    image=$1
    header=$(dumpe2fs -h "$image" 2>/dev/null)
    printf '%s\n' "$header" | sed -n 's/^Filesystem features: *//p'

    if ! printf '%s\n' "$header" |
        grep -Eq '(^|[[:space:]])meta_bg([[:space:]]|$)'; then
        echo "meta_bg feature missing from ${image}" >&2
        exit 1
    fi

    if ! printf '%s\n' "$header" | grep -Eq '^Filesystem state:[[:space:]]*clean'; then
        echo "${image} is not clean" >&2
        exit 1
    fi
}

run_case() {
    label=$1
    size=$2
    block_size=$3

    fixture=${work}/meta-bg-${label}.img
    output=${work}/meta-bg-${label}-out.img
    log=${work}/meta-bg-${label}.log

    E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b "${block_size}" \
        -O 'meta_bg,^resize_inode' -d "$root" "$fixture" "$size"

    check_fsck "$fixture" "${work}/meta-bg-${label}-fixture-fsck.log"
    check_meta_bg_header "$fixture"

    run_tool "$tool" "$fixture" "$output" normal >"$log" 2>&1
    cat "$log"

    if ! grep -qx 'OK' "$log"; then
        echo "ext4 meta_bg VFS tool did not report OK for ${label}" >&2
        exit 1
    fi

    check_fsck "$output" "${work}/meta-bg-${label}-output-fsck.log"
    check_meta_bg_header "$output"

    content=$(debugfs -R 'cat /result/persisted.txt' "$output" 2>/dev/null || true)
    printf '%s\n' "$content"

    if ! printf '%s\n' "$content" | grep -q 'persisted through ext4 module'; then
        echo "persisted.txt content missing from meta_bg ${label} image" >&2
        exit 1
    fi
}

run_sparse_case() {
    sparse_img="${work}/meta-bg-1t.img"

    if ! truncate -s 1T "${sparse_img}" 2>"${work}/truncate.log"; then
        rm -f "${sparse_img}"
        fallback=${EXT4_META_BG_FALLBACK_DIR:-${TMPDIR:-/tmp}/astia-ext4-meta-bg}
        mkdir -p "${fallback}"
        sparse_img="${fallback}/meta-bg-1t.img"
        echo "1 TiB sparse image unsupported in ${work}; using fallback ${sparse_img}"
    fi

    truncate -s 1T "${sparse_img}"

    E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 4096 \
        -O 'meta_bg,^resize_inode' "${sparse_img}"

    check_fsck "$sparse_img" "${work}/meta-bg-1t-fixture-fsck.log"
    check_meta_bg_header "$sparse_img"

    mount_log="${work}/meta-bg-1t-mount.log"
    run_tool "$sparse_tool" "$sparse_img" mount >"${mount_log}" 2>&1
    cat "${mount_log}"

    if ! grep -qx 'OK' "${mount_log}"; then
        echo "sparse meta_bg mount tool did not report OK" >&2
        exit 1
    fi

    check_fsck "$sparse_img" "${work}/meta-bg-1t-output-fsck.log"
    check_meta_bg_header "$sparse_img"

    expected="${work}/meta-bg-expected.bin"
    actual="${work}/meta-bg-large.bin"

    python3 - "${expected}" <<'PY'
import sys

with open(sys.argv[1], "wb") as handle:
    handle.write(bytes((index * 37 + 11) & 0xFF for index in range(8192)))
PY

    debugfs -R 'cat /bigdir/large.txt' "$sparse_img" >"${actual}" 2>/dev/null

    if ! cmp -s "${expected}" "${actual}"; then
        echo "debugfs content of /bigdir/large.txt does not match" >&2
        exit 1
    fi

    echo "debugfs /bigdir/large.txt: $(wc -c <"${actual}") bytes match"
}

run_case 1k 16M 1024
run_case 4k 64M 4096
run_sparse_case

printf 'ext4 meta_bg image test passed\n'
