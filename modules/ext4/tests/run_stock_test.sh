#!/bin/sh
set -eu

tool=${1:?tool path required}
work=${2:-${EXT4_STOCK_DIR:-${TMPDIR:-/tmp}/astia-ext4-stock}}

rm -rf "${work}"
mkdir -p "${work}"

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT

mkdir -p "$root/etc" "$root/dir"
printf 'read-only ext4 fixture\n' >"$root/etc/known.txt"
printf 'nested\n' >"$root/dir/nested.txt"

launcher=${EXT4_STOCK_VFS_LAUNCHER:-}
if [ -z "$launcher" ] && command -v setarch >/dev/null 2>&1; then
    launcher='setarch -R'
fi

run_case() {
    label=$1
    size=$2
    block_size=$3

    fixture=${work}/stock-${label}.img
    output=${work}/stock-${label}-out.img
    log=${work}/stock-${label}.log

    E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b "${block_size}" \
        -d "$root" "$fixture" "$size"
    e2fsck -fn "$fixture"

    if [ -n "$launcher" ]; then
        $launcher "$tool" "$fixture" "$output" normal >"$log" 2>&1
    else
        "$tool" "$fixture" "$output" normal >"$log" 2>&1
    fi

    cat "$log"

    if ! grep -qx 'OK' "$log"; then
        echo "ext4 stock VFS tool did not report OK for ${label}" >&2
        exit 1
    fi

    e2fsck -fn "$output"

    if dumpe2fs -h "$output" 2>/dev/null | grep -q 'needs_recovery'; then
        echo "stock ${label} output still needs recovery" >&2
        exit 1
    fi

    content=$(debugfs -R 'cat /result/persisted.txt' "$output" 2>/dev/null || true)
    printf '%s\n' "$content"

    if ! printf '%s\n' "$content" | grep -q 'persisted through ext4 module'; then
        echo "persisted.txt content missing from stock ${label} image" >&2
        exit 1
    fi
}

run_feature_case() {
    label=$1
    features=$2
    expected=$3
    projid=$4
    quota=$5

    fixture=${work}/feature-${label}.img
    output=${work}/feature-${label}-out.img
    log=${work}/feature-${label}.log

    E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 \
        -O "$features" -d "$root" "$fixture" 16M

    if [ "$projid" = "1" ]; then
        debugfs -w -R 'set_inode_field / projid 4242' "$fixture" \
            >/dev/null 2>&1
    fi

    if [ "$quota" = "1" ]; then
        e2fsck -fy "$fixture" >"${work}/feature-${label}-prep.log" 2>&1 || true
    fi

    e2fsck -fn "$fixture"

    header=$(dumpe2fs -h "$fixture" 2>/dev/null)
    printf '%s\n' "$header" | sed -n 's/^Filesystem features: *//p'

    if ! printf '%s\n' "$header" |
        grep -Eq "(^|[[:space:]])${expected}([[:space:]]|$)"; then
        echo "feature ${expected} missing from ${label} fixture" >&2
        exit 1
    fi

    if ! printf '%s\n' "$header" | grep -Eq '^Filesystem state:[[:space:]]*clean'; then
        echo "${label} fixture is not clean" >&2
        exit 1
    fi

    if [ -n "$launcher" ]; then
        $launcher "$tool" "$fixture" "$output" normal >"$log" 2>&1
    else
        "$tool" "$fixture" "$output" normal >"$log" 2>&1
    fi

    cat "$log"

    if ! grep -qx 'OK' "$log"; then
        echo "ext4 stock VFS tool did not report OK for ${label}" >&2
        exit 1
    fi

    if [ "$quota" = "1" ]; then
        if e2fsck -fn "$output" >"${work}/feature-${label}-fsck.log" 2>&1; then
            printf 'no quota drift reported on %s output\n' "$label"
        else
            cat "${work}/feature-${label}-fsck.log"

            if ! grep -q 'QUOTA WARNING' "${work}/feature-${label}-fsck.log"; then
                echo "${label} output failed for a reason other than quota" >&2
                exit 1
            fi

            if grep -Eq 'Inode [0-9]+ |Block [0-9]+ |Directory inode' \
                "${work}/feature-${label}-fsck.log"; then
                echo "${label} output has non-quota e2fsck errors" >&2
                exit 1
            fi
        fi

        e2fsck -fy "$output" >"${work}/feature-${label}-reconcile.log" 2>&1 || true
    fi

    e2fsck -fn "$output"

    if dumpe2fs -h "$output" 2>/dev/null | grep -q 'needs_recovery'; then
        echo "${label} output still needs recovery" >&2
        exit 1
    fi

    if ! dumpe2fs -h "$output" 2>/dev/null |
        grep -Eq "(^|[[:space:]])${expected}([[:space:]]|$)"; then
        echo "feature ${expected} lost from ${label} output" >&2
        exit 1
    fi

    content=$(debugfs -R 'cat /result/persisted.txt' "$output" 2>/dev/null || true)
    printf '%s\n' "$content"

    if ! printf '%s\n' "$content" | grep -q 'persisted through ext4 module'; then
        echo "persisted.txt content missing from ${label} image" >&2
        exit 1
    fi

    if [ "$projid" = "1" ]; then
        root_stat=$(debugfs -R 'stat /' "$output" 2>/dev/null || true)
        printf '%s\n' "$root_stat"

        if ! printf '%s\n' "$root_stat" |
            grep -Eq 'Project:[[:space:]]+4242'; then
            echo "i_projid was not preserved across the mount (${label})" >&2
            exit 1
        fi
    fi
}

run_case 1k 16M 1024
run_case 4k 128M 4096
run_feature_case quota quota quota 1 1
run_feature_case project project project 1 0
run_feature_case verity verity verity 0 0

printf 'ext4 stock image test passed\n'
