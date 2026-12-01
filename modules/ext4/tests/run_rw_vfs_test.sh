#!/bin/sh
set -eu

launcher=${1:-}
tool=${2:?tool path required}

work=${EXT4_RW_DIR:-${TMPDIR:-/tmp}/astia-ext4-rw}

rm -rf "${work}"
mkdir -p "${work}"

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT

mkdir -p "$root/etc" "$root/dir"
printf 'read-only ext4 fixture\n' >"$root/etc/known.txt"
printf 'nested\n' >"$root/dir/nested.txt"

run_pass() {
    label=$1
    parking=$2

    fixture=${work}/fixture-${label}.img
    out=${work}/result-${label}.img

    E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
        -O '^has_journal,^64bit,^flex_bg,^orphan_file,^metadata_csum_seed' \
        -d "$root" "$fixture" 16M
    e2fsck -fn "$fixture"

    if [ "$parking" = "1" ]; then
        run_env="EXT4_RW_PARKING=1"
    else
        run_env=""
    fi

    if [ -n "$launcher" ]; then
        env $run_env "$launcher" -R "$tool" "$fixture" "$out" \
            >"${work}/tool-${label}.log" 2>&1
    else
        env $run_env "$tool" "$fixture" "$out" \
            >"${work}/tool-${label}.log" 2>&1
    fi

    cat "${work}/tool-${label}.log"

    if ! grep -qx 'OK' "${work}/tool-${label}.log"; then
        echo "ext4 read-write VFS tool did not report OK (${label})" >&2
        exit 1
    fi

    if [ "$parking" = "1" ] &&
        ! grep -Eq '^PARKED [1-9][0-9]*$' "${work}/tool-${label}.log"; then
        echo "parking device did not report any parked requests (${label})" >&2
        exit 1
    fi

    e2fsck -fn "$out"

    header=$(dumpe2fs -h "$out" 2>/dev/null)
    printf '%s\n' "$header"

    mount_count=$(printf '%s\n' "$header" |
        sed -n 's/^Mount count: *//p' | head -n 1)

    if [ -z "$mount_count" ] || [ "$mount_count" -lt 1 ]; then
        echo "mount count was not incremented (${label}): ${mount_count:-missing}" >&2
        exit 1
    fi

    if ! printf '%s\n' "$header" |
        grep -Eq '^Filesystem state:[[:space:]]*clean'; then
        echo "filesystem state is not clean (${label})" >&2
        exit 1
    fi

    times=$(debugfs -R 'stat /times' "$out" 2>/dev/null || true)
    printf '%s\n' "$times"

    # debugfs prints the raw ext4 *_extra word in the second hex field, i.e.
    # (nanoseconds << 2) | epoch_bits, not the decoded nanosecond value.
    if ! printf '%s\n' "$times" | grep -q 'atime: 0x6553f101:1d6f3454'; then
        echo "times atime seconds/nanoseconds missing (${label})" >&2
        exit 1
    fi

    if ! printf '%s\n' "$times" | grep -q 'mtime: 0x6553f102:eb79a2c4'; then
        echo "times mtime seconds/nanoseconds missing (${label})" >&2
        exit 1
    fi

    if ! printf '%s\n' "$times" | grep -q 'ctime: 0x6553f103:77359400'; then
        echo "times ctime seconds/nanoseconds missing (${label})" >&2
        exit 1
    fi

    content=$(debugfs -R 'cat /result/persisted.txt' "$out" 2>/dev/null)
    printf '%s\n' "$content"

    if ! printf '%s\n' "$content" | grep -q 'persisted through ext4 module'; then
        echo "persisted.txt content missing (${label})" >&2
        exit 1
    fi

    listing=$(debugfs -R 'ls -l /' "$out" 2>/dev/null)
    printf '%s\n' "$listing"

    for name in etc dir result; do
        if ! printf '%s\n' "$listing" | grep -Eq "(^|[[:space:]])${name}$"; then
            echo "expected directory ${name} missing from / (${label})" >&2
            exit 1
        fi
    done

    for name in hello sub; do
        if printf '%s\n' "$listing" | grep -Eq "(^|[[:space:]])${name}$"; then
            echo "removed node ${name} survived the delete phase (${label})" >&2
            exit 1
        fi
    done

    before=$(debugfs -R 'stat /etc/known.txt' "$fixture" 2>/dev/null)
    after=$(debugfs -R 'stat /etc/known.txt' "$out" 2>/dev/null)

    if [ "$before" != "$after" ]; then
        echo "/etc/known.txt changed (${label})" >&2
        printf '%s\n' "$before" >&2
        printf '%s\n' "$after" >&2
        exit 1
    fi
}

run_pass sync 0
run_pass parking 1

run_mount_count() {
    fixture=${work}/mount-count.img
    first=${work}/mount-count-1.img
    second=${work}/mount-count-2.img

    E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
        -O '^has_journal,^64bit,^flex_bg,^orphan_file,^metadata_csum_seed' \
        -d "$root" "$fixture" 16M
    tune2fs -c 0 "$fixture" >/dev/null
    debugfs -w -R 'ssv max_mnt_count 0' "$fixture" >/dev/null 2>&1
    e2fsck -fn "$fixture"

    if [ -n "$launcher" ]; then
        "$launcher" -R "$tool" "$fixture" "$first" mount-count \
            >"${work}/tool-mount-count-1.log" 2>&1
    else
        "$tool" "$fixture" "$first" mount-count \
            >"${work}/tool-mount-count-1.log" 2>&1
    fi
    cat "${work}/tool-mount-count-1.log"
    grep -qx 'OK' "${work}/tool-mount-count-1.log"
    e2fsck -fn "$first"

    header=$(dumpe2fs -h "$first" 2>/dev/null)
    printf '%s\n' "$header"
    count=$(printf '%s\n' "$header" |
        sed -n 's/^Mount count: *//p' | head -n 1)
    max=$(printf '%s\n' "$header" |
        sed -n 's/^Maximum mount count: *//p' | head -n 1)

    if [ "$count" != "1" ] || [ "$max" != "0" ]; then
        echo "first mount count ${count:-missing} (max ${max:-missing})" >&2
        exit 1
    fi

    if [ -n "$launcher" ]; then
        "$launcher" -R "$tool" "$first" "$second" mount-count \
            >"${work}/tool-mount-count-2.log" 2>&1
    else
        "$tool" "$first" "$second" mount-count \
            >"${work}/tool-mount-count-2.log" 2>&1
    fi
    cat "${work}/tool-mount-count-2.log"
    grep -qx 'OK' "${work}/tool-mount-count-2.log"
    e2fsck -fn "$second"

    header=$(dumpe2fs -h "$second" 2>/dev/null)
    printf '%s\n' "$header"
    count=$(printf '%s\n' "$header" |
        sed -n 's/^Mount count: *//p' | head -n 1)

    if [ "$count" != "2" ]; then
        echo "second mount count ${count:-missing}" >&2
        exit 1
    fi
}

run_mount_count

printf 'ext4 read-write VFS test passed\n'
