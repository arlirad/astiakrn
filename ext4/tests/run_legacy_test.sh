#!/bin/sh
set -eu

tool=${1:?tool path required}
work=${2:-${EXT4_LEGACY_DIR:-${TMPDIR:-/tmp}/astia-ext4-legacy}}

rm -rf "${work}"
mkdir -p "${work}"

root=$(mktemp -d)

cleanup() {
    rm -rf "$root"
}
trap cleanup EXIT

mkdir -p "$root/dir"
printf 'nested\n' >"$root/dir/nested.txt"
printf 'filetype-less ext2 payload\n' >"$root/plain.txt"

write_pattern() {
    path=$1
    size=$2

    python3 - "$path" "$size" <<'PY'
import sys

path = sys.argv[1]
size = int(sys.argv[2])

with open(path, 'wb') as handle:
    handle.write(bytes((i * 37 + 11) & 0xFF for i in range(size)))
PY
}

write_pattern "$root/big.bin" $((200 * 1024))

launcher=${EXT4_LEGACY_LAUNCHER:-}
if [ -z "$launcher" ] && command -v setarch >/dev/null 2>&1; then
    launcher='setarch -R'
fi

run_tool() {
    mode=$1
    input=$2
    output=$3
    log=$4

    if [ -n "$launcher" ]; then
        $launcher "$tool" "$input" "$output" "$mode" >"$log" 2>&1
    else
        "$tool" "$input" "$output" "$mode" >"$log" 2>&1
    fi

    cat "$log"

    if ! grep -qx 'OK' "$log"; then
        echo "ext4 legacy tool did not report OK for ${mode}" >&2
        exit 1
    fi
}

echo "== ext3: legacy indirect-block read =="
ext3=${work}/legacy-ext3.img
ext3_out=${work}/legacy-ext3-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext3 -b 1024 -I 128 \
    -d "$root" "$ext3" 32M
e2fsck -fn "$ext3"

run_tool legacy-rw-read "$ext3" "$ext3_out" "${work}/legacy-ext3.log"

e2fsck -fn "$ext3"
e2fsck -fn "$ext3_out"

echo "== ext2: legacy indirect-block read =="
ext2=${work}/legacy-ext2.img
ext2_out=${work}/legacy-ext2-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext2 -b 1024 -I 128 \
    -d "$root" "$ext2" 16M
e2fsck -fn "$ext2"

run_tool legacy-rw-read "$ext2" "$ext2_out" "${work}/legacy-ext2.log"

e2fsck -fn "$ext2"
e2fsck -fn "$ext2_out"

echo "== ext2: filetype-less dirent read =="
ext2_plain=${work}/legacy-ext2-nofiletype.img
ext2_plain_out=${work}/legacy-ext2-nofiletype-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext2 -b 1024 -I 128 \
    -O '^filetype' \
    -d "$root" "$ext2_plain" 16M
e2fsck -fn "$ext2_plain"

if ! dumpe2fs -h "$ext2_plain" 2>/dev/null |
    sed -n 's/^Filesystem features: *//p' | grep -qvw 'filetype'; then
    echo "filetype-less fixture still advertises the filetype feature" >&2
    exit 1
fi

run_tool legacy-read "$ext2_plain" "$ext2_plain_out" \
    "${work}/legacy-ext2-nofiletype.log"

e2fsck -fn "$ext2_plain"
e2fsck -fn "$ext2_plain_out"

plain=$(debugfs -R 'cat /plain.txt' "$ext2_plain_out" 2>/dev/null || true)

if [ "$plain" != 'filetype-less ext2 payload' ]; then
    echo "filetype-less /plain.txt content mismatch: ${plain:-missing}" >&2
    exit 1
fi

echo "== ext4: bigalloc cluster read =="
bigalloc=${work}/legacy-bigalloc.img
bigalloc_out=${work}/legacy-bigalloc-out.img

if E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 4096 \
    -O bigalloc -C 16384 -I 256 -d "$root" "$bigalloc" 64M; then
    e2fsck -fn "$bigalloc"

    if ! dumpe2fs -h "$bigalloc" 2>/dev/null |
        sed -n 's/^Filesystem features: *//p' | grep -qw 'bigalloc'; then
        echo "bigalloc fixture does not advertise the bigalloc feature" >&2
        exit 1
    fi

    run_tool legacy-read "$bigalloc" "$bigalloc_out" \
        "${work}/legacy-bigalloc.log"

    e2fsck -fn "$bigalloc"
    e2fsck -fn "$bigalloc_out"

    if ! cmp -s "$bigalloc" "$bigalloc_out"; then
        echo "bigalloc image changed during a read-only mount" >&2
        exit 1
    fi
else
    echo "bigalloc fixture could not be created; skipping bigalloc phase" >&2
fi

echo "== ext4: inline_data file and directory read =="
inline_root=${work}/inline-root
mkdir -p "$inline_root/inl" "$inline_root/dir"

write_pattern "$inline_root/tiny.txt" 30
write_pattern "$inline_root/small.txt" 100
write_pattern "$inline_root/block.txt" 200

printf 'inline nested payload\n' >"$inline_root/inl/nested.txt"
printf 'dir nested payload\n' >"$inline_root/dir/nested.txt"

inline=${work}/inline.img
inline_out=${work}/inline-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
    -O inline_data -d "$inline_root" "$inline" 16M
e2fsck -fn "$inline"

if ! dumpe2fs -h "$inline" 2>/dev/null |
    sed -n 's/^Filesystem features: *//p' | grep -qw 'inline_data'; then
    echo "inline_data fixture does not advertise the inline_data feature" >&2
    exit 1
fi

tiny_stat=$(debugfs -R 'stat /tiny.txt' "$inline" 2>/dev/null)
printf '%s\n' "$tiny_stat"

if ! printf '%s\n' "$tiny_stat" | grep -q 'Flags: 0x10000000'; then
    echo "/tiny.txt does not carry the inline-data flag" >&2
    exit 1
fi

if ! debugfs -R 'stat /small.txt' "$inline" 2>/dev/null |
    grep -q 'Size of inline data: 100'; then
    echo "/small.txt is not stored inline with a system.data value" >&2
    exit 1
fi

if debugfs -R 'stat /block.txt' "$inline" 2>/dev/null |
    grep -q 'Flags: 0x10000000'; then
    echo "/block.txt was expected to spill to normal blocks" >&2
    exit 1
fi

run_tool inline-read "$inline" "$inline_out" "${work}/inline.log"

e2fsck -fn "$inline"
e2fsck -fn "$inline_out"

if ! cmp -s "$inline" "$inline_out"; then
    echo "inline_data image changed during a read-only mount" >&2
    exit 1
fi

echo "== ext4: indirect-block inode free =="
small_root=${work}/small-root
mkdir -p "$small_root"

write_pattern "$small_root/legacy.bin" 700

indirect=${work}/legacy-indirect.img
indirect_out=${work}/legacy-indirect-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
    -O '^64bit,^metadata_csum,^orphan_file,^flex_bg' \
    -d "$small_root" "$indirect" 16M
e2fsck -fn "$indirect"

first=$(debugfs -R 'blocks /legacy.bin' "$indirect" 2>/dev/null |
    tr -d '[:space:]')

case "$first" in
'' | *[!0-9]*)
    echo "could not read legacy.bin's first physical block" >&2
    exit 1
    ;;
esac

commands=${work}/craft.debugfs

{
    printf 'set_inode_field /legacy.bin flags 0\n'
    printf 'set_inode_field /legacy.bin block[0] %s\n' "$first"

    for index in 1 2 3 4 5 6 7 8 9 10 11 12 13 14; do
        printf 'set_inode_field /legacy.bin block[%s] 0\n' "$index"
    done
} >"$commands"

debugfs -w -f "$commands" "$indirect" >/dev/null 2>&1

crafted=$(debugfs -R 'stat /legacy.bin' "$indirect" 2>/dev/null)
printf '%s\n' "$crafted"

if ! printf '%s\n' "$crafted" | grep -q 'Flags: 0x0'; then
    echo "legacy.bin still has the extents flag" >&2
    exit 1
fi

if ! printf '%s\n' "$crafted" | grep -Eq "\(0\):${first}([^0-9]|$)"; then
    echo "legacy.bin does not point at block ${first}" >&2
    exit 1
fi

e2fsck -fn "$indirect"

run_tool legacy-unlink "$indirect" "$indirect_out" \
    "${work}/legacy-indirect.log"

e2fsck -fn "$indirect_out"

if debugfs -R 'stat /legacy.bin' "$indirect_out" 2>/dev/null |
    grep -q 'Inode:'; then
    echo "legacy.bin survived the unlink" >&2
    exit 1
fi

printf 'ext4 legacy image test passed\n'
