#!/bin/sh
set -eu

tool=${1:?tool path required}
work=${2:-${EXT3_RW_DIR:-${TMPDIR:-/tmp}/astia-ext3-rw}}

rm -rf "${work}"
mkdir -p "${work}"

root=$(mktemp -d)

cleanup() {
    rm -rf "$root"
}
trap cleanup EXIT

printf 'ext3 seed payload\n' >"$root/seed.txt"
mkdir -p "$root/seeddir"
printf 'nested seed\n' >"$root/seeddir/nested.txt"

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

launcher=${EXT3_RW_LAUNCHER:-}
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
        echo "ext4 read-write tool did not report OK for ${mode}" >&2
        exit 1
    fi
}

needs_recovery() {
    dumpe2fs -h "$1" 2>/dev/null | grep -q 'needs_recovery'
}

echo "== ext3: indirect-block read-write =="
ext3=${work}/ext3.img
ext3_out=${work}/ext3-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext3 -b 1024 -I 128 \
    -d "$root" "$ext3" 32M
e2fsck -fn "$ext3"

run_tool ext3-rw "$ext3" "$ext3_out" "${work}/ext3.log"

e2fsck -fn "$ext3_out"

write_pattern "${work}/expected-100k.bin" $((100 * 1024))

debugfs -R "dump /big.bin ${work}/big-dump.bin" "$ext3_out" >/dev/null 2>&1

if ! cmp "${work}/expected-100k.bin" "${work}/big-dump.bin"; then
    echo "/big.bin content mismatch after truncate" >&2
    exit 1
fi

big_stat=$(debugfs -R 'stat /big.bin' "$ext3_out" 2>/dev/null)
printf '%s\n' "$big_stat"

if ! printf '%s\n' "$big_stat" |
    grep -q 'Size: 102400'; then
    echo "unexpected /big.bin size" >&2
    exit 1
fi

if ! printf '%s\n' "$big_stat" |
    grep -q 'Blockcount: 202'; then
    echo "unexpected /big.bin block count after truncate" >&2
    exit 1
fi

if ! printf '%s\n' "$big_stat" |
    grep -q '(IND):'; then
    echo "/big.bin has no single indirect block" >&2
    exit 1
fi

if printf '%s\n' "$big_stat" |
    grep -q '(DIND):'; then
    echo "/big.bin kept a double indirect block after truncate" >&2
    exit 1
fi

listing=$(debugfs -R 'ls -l /' "$ext3_out" 2>/dev/null)
printf '%s\n' "$listing"

if ! printf '%s\n' "$listing" |
    grep -Eq '[[:space:]]big\.bin$'; then
    echo "/big.bin missing from /" >&2
    exit 1
fi

if printf '%s\n' "$listing" |
    grep -Eq '[[:space:]]sub2$'; then
    echo "removed directory sub2 survived" >&2
    exit 1
fi

seed=$(debugfs -R 'cat /seed.txt' "$ext3_out" 2>/dev/null || true)

if [ "$seed" != 'ext3 seed payload' ]; then
    echo "seed file content mismatch: ${seed:-missing}" >&2
    exit 1
fi

echo "== ext2: indirect-block read-write =="
ext2=${work}/ext2.img
ext2_out=${work}/ext2-out.img

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext2 -b 1024 -I 128 \
    -d "$root" "$ext2" 16M
e2fsck -fn "$ext2"

run_tool ext2-rw "$ext2" "$ext2_out" "${work}/ext2.log"

e2fsck -fn "$ext2_out"

if debugfs -R 'stat /phase.bin' "$ext2_out" 2>/dev/null |
    grep -q 'Inode:'; then
    echo "phase.bin survived the ext2 unlink" >&2
    exit 1
fi

echo "== ext3: journal replay with indirect inodes =="
crash=${work}/ext3-crash.img

cp "$ext3" "$crash"
run_tool crash "$crash" "$crash" "${work}/ext3-crash.log"

if ! needs_recovery "$crash"; then
    echo "crash image is missing needs_recovery" >&2
    exit 1
fi

run_tool recover "$crash" "$crash" "${work}/ext3-recover.log"

e2fsck -fn "$crash"

if needs_recovery "$crash"; then
    echo "recovered ext3 image still needs recovery" >&2
    exit 1
fi

write_pattern "${work}/expected-crash.bin" 8192

debugfs -R "dump /crash/keep.txt ${work}/keep-dump.bin" "$crash" \
    >/dev/null 2>&1

if ! cmp "${work}/expected-crash.bin" "${work}/keep-dump.bin"; then
    echo "recovered /crash/keep.txt content mismatch" >&2
    exit 1
fi

printf 'ext3 read-write indirect-block test passed\n'
