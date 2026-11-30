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
    shift 4

    if [ -n "$launcher" ]; then
        $launcher "$tool" "$input" "$output" "$mode" "$@" >"$log" 2>&1
    else
        "$tool" "$input" "$output" "$mode" "$@" >"$log" 2>&1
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

echo "== ext4: bigalloc cluster read and write =="
bigalloc=${work}/legacy-bigalloc.img
bigalloc_out=${work}/legacy-bigalloc-out.img
bigalloc_rw=${work}/legacy-bigalloc-rw.img

if E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 4096 \
    -O bigalloc -C 16384 -I 256 -d "$root" "$bigalloc" 64M; then
    e2fsck -fn "$bigalloc"

    if ! dumpe2fs -h "$bigalloc" 2>/dev/null |
        sed -n 's/^Filesystem features: *//p' | grep -qw 'bigalloc'; then
        echo "bigalloc fixture does not advertise the bigalloc feature" >&2
        exit 1
    fi

    run_tool legacy-rw-read "$bigalloc" "$bigalloc_out" \
        "${work}/legacy-bigalloc.log"

    e2fsck -fn "$bigalloc_out"

    run_tool bigalloc-rw "$bigalloc_out" "$bigalloc_rw" \
        "${work}/legacy-bigalloc-rw.log"

    e2fsck -fn "$bigalloc_rw"

    cluster_stat=$(debugfs -R 'stat /cluster.bin' "$bigalloc_rw" 2>/dev/null)
    printf '%s\n' "$cluster_stat"

    if ! printf '%s\n' "$cluster_stat" | grep -q 'Size: 102400'; then
        echo "/cluster.bin was not truncated to 100 KiB" >&2
        exit 1
    fi

    if ! printf '%s\n' "$cluster_stat" | grep -q 'Blockcount: 224'; then
        echo "/cluster.bin i_blocks does not charge seven 16 KiB clusters" >&2
        exit 1
    fi

    if ! printf '%s\n' "$cluster_stat" | grep -q '(0-24):'; then
        echo "/cluster.bin extents do not cover its 25 blocks" >&2
        exit 1
    fi

    cluster_start=$(printf '%s\n' "$cluster_stat" |
        sed -n 's/.*(0-24):\([0-9]*\)-[0-9]*.*/\1/p')

    case "$cluster_start" in
    '' | *[!0-9]*)
        echo "could not read /cluster.bin's first physical block" >&2
        exit 1
        ;;
    esac

    if [ $((cluster_start % 4)) -ne 0 ]; then
        echo "/cluster.bin extent is not cluster aligned: ${cluster_start}" >&2
        exit 1
    fi

    write_pattern "${work}/bigalloc-truncated.expected" $((100 * 1024))

    debugfs -R "dump /cluster.bin ${work}/bigalloc-truncated.actual" "$bigalloc_rw" \
        >/dev/null 2>&1

    if ! cmp -s "${work}/bigalloc-truncated.expected" \
        "${work}/bigalloc-truncated.actual"; then
        echo "/cluster.bin content mismatch after cluster truncate" >&2
        exit 1
    fi

    if ! debugfs -R 'ls -l /' "$bigalloc_rw" 2>/dev/null | grep -Eq \
        '(^|[[:space:]])clusterdir([[:space:]]|$)'; then
        echo "/clusterdir is missing after the bigalloc write phase" >&2
        exit 1
    fi
else
    echo "bigalloc fixture could not be created; skipping bigalloc phase" >&2
fi

echo "== ext4: verity inode content gate =="
verity=${work}/legacy-verity.img
verity_out=${work}/legacy-verity-out.img
verity_log=${work}/legacy-verity.log

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
    -O verity -d "$root" "$verity" 32M
e2fsck -fn "$verity"

run_tool verity-gate "$verity" "$verity_out" "$verity_log"

for expected in 'VERITY_WRITE -EPERM' 'VERITY_TRUNCATE -EPERM' \
    'VERITY_OPEN_TRUNC -EPERM' 'VERITY_ASYNC_WRITE -EPERM' 'VERITY_CHMOD 0'; do
    if ! grep -qx "$expected" "$verity_log"; then
        echo "verity gate did not report ${expected}" >&2
        exit 1
    fi
done

if ! grep -qx 'VERITY_READ 4096' "$verity_log"; then
    echo "verity read did not return the written bytes" >&2
    exit 1
fi

verity_fsck=${work}/legacy-verity-fsck.log

if ! e2fsck -fn "$verity_out" >"$verity_fsck" 2>&1; then
    cat "$verity_fsck"
    echo "e2fsck rejected the verity output image" >&2
    exit 1
fi

cat "$verity_fsck"

if ! grep -q 'Pass 5:' "$verity_fsck"; then
    echo "verity fsck did not reach Pass 5" >&2
    exit 1
fi

verity_stat=$(debugfs -R 'stat /verity.bin' "$verity_out" 2>/dev/null || true)
printf '%s\n' "$verity_stat"

if ! printf '%s\n' "$verity_stat" | grep -q 'Size: 4096'; then
    echo "/verity.bin size changed across the refused writes" >&2
    exit 1
fi

if ! printf '%s\n' "$verity_stat" | grep -q 'Flags: 0x180000'; then
    echo "/verity.bin does not carry EXT4_VERITY_FL with extents" >&2
    exit 1
fi

if printf '%s\n' "$verity_stat" | grep -q 'Extended attributes:'; then
    echo "/verity.bin unexpectedly carries extended attributes" >&2
    exit 1
fi

if debugfs -R 'ea_list /verity.bin' "$verity_out" 2>/dev/null |
    grep -q 'system\.'; then
    echo "/verity.bin unexpectedly carries a system xattr" >&2
    exit 1
fi

echo "== ext4: bigalloc lazy BLOCK_UNINIT rebuild =="
uninit=${work}/legacy-bigalloc-uninit.img
uninit_marked=${work}/legacy-bigalloc-uninit-marked.img
uninit_filled=${work}/legacy-bigalloc-uninit-filled.img

if E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 2048 -I 256 \
    -O bigalloc,^flex_bg -C 4096 -d "$root" "$uninit" 192M; then
    e2fsck -fn "$uninit"

    uninit_header=$(dumpe2fs -h "$uninit" 2>/dev/null)

    if ! printf '%s\n' "$uninit_header" |
        sed -n 's/^Filesystem features: *//p' | grep -qw 'bigalloc'; then
        echo "BLOCK_UNINIT fixture does not advertise bigalloc" >&2
        exit 1
    fi

    group1_before=$(dumpe2fs "$uninit" 2>/dev/null |
        sed -n '/^Group 1:/,/^Group 2:/p')
    printf '%s\n' "$group1_before"

    if ! printf '%s\n' "$group1_before" | grep -q 'INODE_UNINIT'; then
        echo "group 1 is not lazy-initialised as expected" >&2
        exit 1
    fi

    if printf '%s\n' "$group1_before" | grep -q 'BLOCK_UNINIT'; then
        echo "group 1 already carries BLOCK_UNINIT; skipping the mark step"
        uninit_marked=$uninit
    else
        run_tool bigalloc-mark-uninit "$uninit" "$uninit_marked" \
            "${work}/legacy-bigalloc-uninit-mark.log" 1
    fi

    group1_marked=$(dumpe2fs "$uninit_marked" 2>/dev/null |
        sed -n '/^Group 1:/,/^Group 2:/p')
    printf '%s\n' "$group1_marked"

    if ! printf '%s\n' "$group1_marked" | grep -q 'BLOCK_UNINIT'; then
        echo "group 1 does not carry BLOCK_UNINIT before the fill" >&2
        exit 1
    fi

    e2fsck -fn "$uninit_marked"

    run_tool bigalloc-fill "$uninit_marked" "$uninit_filled" \
        "${work}/legacy-bigalloc-uninit-fill.log"

    uninit_fsck=${work}/legacy-bigalloc-uninit-fsck.log

    if ! e2fsck -fn "$uninit_filled" >"$uninit_fsck" 2>&1; then
        cat "$uninit_fsck"
        echo "e2fsck rejected the rebuilt BLOCK_UNINIT image" >&2
        exit 1
    fi

    cat "$uninit_fsck"

    if ! grep -q 'Pass 5:' "$uninit_fsck"; then
        echo "BLOCK_UNINIT fsck did not reach Pass 5" >&2
        exit 1
    fi

    group1_after=$(dumpe2fs "$uninit_filled" 2>/dev/null |
        sed -n '/^Group 1:/,/^Group 2:/p')
    printf '%s\n' "$group1_after"

    if printf '%s\n' "$group1_after" | grep -q 'BLOCK_UNINIT'; then
        echo "BLOCK_UNINIT was not cleared after the rebuild" >&2
        exit 1
    fi

    sb_free=$(dumpe2fs -h "$uninit_filled" 2>/dev/null |
        sed -n 's/^Free blocks: *//p')
    group_free_sum=$(dumpe2fs "$uninit_filled" 2>/dev/null |
        awk '/free clusters/ { sum += $1 } END { print sum }')

    printf 'superblock free blocks %s, group free clusters %s\n' \
        "$sb_free" "$group_free_sum"

    if [ "$sb_free" -ne $((group_free_sum * 2)) ]; then
        echo "superblock and group free counts disagree" >&2
        exit 1
    fi

    for metadata_block in 32768 32769 32864 32865 32866 32867; do
        printf 'testb %s: ' "$metadata_block"

        if debugfs -R "testb $metadata_block" "$uninit_filled" 2>/dev/null |
            grep -q 'marked in use'; then
            echo 'marked in use'
        else
            echo 'free'
            echo "group 1 metadata block ${metadata_block} is not reserved" >&2
            exit 1
        fi
    done

    printf 'testb 65535: '

    if debugfs -R 'testb 65535' "$uninit_filled" 2>/dev/null |
        grep -q 'marked in use'; then
        echo 'marked in use'
        echo "free block 65535 was reserved by the rebuild" >&2
        exit 1
    fi

    echo 'free'

    uninit_stat=$(debugfs -R 'stat /uninit.bin' "$uninit_filled" 2>/dev/null ||
        true)
    printf '%s\n' "$uninit_stat"

    if ! printf '%s\n' "$uninit_stat" |
        grep -q 'Size: 67108864'; then
        echo "/uninit.bin size is wrong after the rebuild" >&2
        exit 1
    fi

    second_extent_start=$(printf '%s\n' "$uninit_stat" |
        grep -oE '\):[0-9]+-[0-9]+' |
        sed 's/):\([0-9]*\)-.*/\1/' | sort -n | tail -1)

    case "$second_extent_start" in
    '' | *[!0-9]*)
        echo "could not read /uninit.bin's extents" >&2
        exit 1
        ;;
    esac

    if [ "$second_extent_start" -lt 32768 ]; then
        echo "/uninit.bin did not allocate inside the rebuilt group" >&2
        exit 1
    fi
else
    echo "BLOCK_UNINIT fixture could not be created; skipping rebuild phase" >&2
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
inline_read=${work}/inline-read.img
inline_out=${work}/inline-out.img
inline_zero=${work}/inline-zero.img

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

run_tool inline-read "$inline" "$inline_read" "${work}/inline.log"

e2fsck -fn "$inline"
e2fsck -fn "$inline_read"

run_tool inline-rw "$inline_read" "$inline_out" "${work}/inline-rw.log"

e2fsck -fn "$inline_out"

if cmp -s "$inline_read" "$inline_out"; then
    echo "inline_data mutations did not change the image" >&2
    exit 1
fi

write_pattern "${work}/inline-small.expected" 300
write_pattern "${work}/inline-tiny.expected" 10
write_pattern "${work}/inline-block.expected" 200

python3 - "${work}/inline-block.expected" <<'PY'
import sys

path = sys.argv[1]

with open(path, 'ab') as handle:
    handle.write(bytes((i * 37 + 11) & 0xFF for i in range(200, 250)))
PY

small_stat=$(debugfs -R 'stat /small.txt' "$inline_out" 2>/dev/null)
printf '%s\n' "$small_stat"

if printf '%s\n' "$small_stat" | grep -q 'Flags: 0x10000000'; then
    echo "/small.txt still carries the inline-data flag" >&2
    exit 1
fi

if ! printf '%s\n' "$small_stat" | grep -q 'Size: 300'; then
    echo "/small.txt was not grown to 300 bytes" >&2
    exit 1
fi

debugfs -R "dump /small.txt ${work}/inline-small.actual" "$inline_out" \
    >/dev/null 2>&1

if ! cmp -s "${work}/inline-small.expected" "${work}/inline-small.actual"; then
    echo "/small.txt content mismatch after de-inline" >&2
    exit 1
fi

tiny_stat=$(debugfs -R 'stat /tiny.txt' "$inline_out" 2>/dev/null)
printf '%s\n' "$tiny_stat"

if ! printf '%s\n' "$tiny_stat" | grep -q 'Size: 10'; then
    echo "/tiny.txt was not truncated to 10 bytes" >&2
    exit 1
fi

debugfs -R "dump /tiny.txt ${work}/inline-tiny.actual" "$inline_out" \
    >/dev/null 2>&1

if ! cmp -s "${work}/inline-tiny.expected" "${work}/inline-tiny.actual"; then
    echo "/tiny.txt prefix mismatch after truncate" >&2
    exit 1
fi

inl_stat=$(debugfs -R 'stat /inl' "$inline_out" 2>/dev/null)
printf '%s\n' "$inl_stat"

if printf '%s\n' "$inl_stat" | grep -q 'Flags: 0x10000000'; then
    echo "/inl still carries the inline-data flag" >&2
    exit 1
fi

inl_listing=$(debugfs -R 'ls -l /inl' "$inline_out" 2>/dev/null)
printf '%s\n' "$inl_listing"

if ! printf '%s\n' "$inl_listing" | grep -Eq '(^|[[:space:]])new\.txt$'; then
    echo "/inl does not list new.txt after de-inline" >&2
    exit 1
fi

if ! printf '%s\n' "$inl_listing" | grep -Eq '(^|[[:space:]])nested\.txt$'; then
    echo "/inl lost nested.txt during de-inline" >&2
    exit 1
fi

printf 'inline child payload\n' >"${work}/inline-new.expected"

debugfs -R "dump /inl/new.txt ${work}/inline-new.actual" "$inline_out" \
    >/dev/null 2>&1

if ! cmp -s "${work}/inline-new.expected" "${work}/inline-new.actual"; then
    echo "/inl/new.txt content mismatch" >&2
    exit 1
fi

debugfs -R "dump /block.txt ${work}/inline-block.actual" "$inline_out" \
    >/dev/null 2>&1

if ! cmp -s "${work}/inline-block.expected" "${work}/inline-block.actual"; then
    echo "/block.txt content mismatch after append" >&2
    exit 1
fi

if debugfs -R 'stat /dir/nested.txt' "$inline_out" 2>/dev/null |
    grep -q 'Inode:'; then
    echo "/dir/nested.txt survived the de-inlined unlink" >&2
    exit 1
fi

echo "== ext4: inline file truncated to zero =="
run_tool inline-truncate-zero "$inline_read" "$inline_zero" \
    "${work}/inline-zero.log"

e2fsck -fn "$inline_zero"

zero_stat=$(debugfs -R 'stat /small.txt' "$inline_zero" 2>/dev/null)
printf '%s\n' "$zero_stat"

if printf '%s\n' "$zero_stat" | grep -q 'Flags: 0x10000000'; then
    echo "/small.txt still carries the inline-data flag after truncate(0)" >&2
    exit 1
fi

if ! printf '%s\n' "$zero_stat" | grep -q 'Size: 0'; then
    echo "/small.txt was not truncated to zero bytes" >&2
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
