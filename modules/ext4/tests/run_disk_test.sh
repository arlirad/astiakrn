#!/bin/sh
set -eu

image=${1:?image path required}
out=${2:?output directory required}
tool=${EXT4_DISK_TOOL:?EXT4_DISK_TOOL must name the ext4_disk_unit binary}

mkdir -p "$(dirname "$image")" "$out"

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT

mkdir -p "$root/etc" "$root/dir"
printf 'read-only ext4 fixture\n' >"$root/etc/known.txt"
printf 'nested\n' >"$root/dir/nested.txt"

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
    -O '^has_journal,^64bit,^flex_bg,^orphan_file,^metadata_csum_seed' \
    -d "$root" "$image" 16M
e2fsck -fn "$image"

cp "$image" "$out/work.img"

result=$("$tool" "$out/work.img")
printf '%s\n' "$result"

if [ "$result" != "OK" ]; then
    echo "ext4_disk fixture tool did not report OK" >&2
    exit 1
fi

e2fsck -fn "$out/work.img"

requests_image="$out/requests.img"
cp "$image" "$requests_image"

requests_result=$("$tool" "$requests_image" requests)
printf '%s\n' "$requests_result"

if [ "$requests_result" != "OK" ]; then
    echo "ext4_disk request-coalescing fixture tool did not report OK" >&2
    exit 1
fi

e2fsck -fn "$requests_image"

fail_image="$out/fail.img"
cp "$image" "$fail_image"

fail_result=$("$tool" "$fail_image" fail)
printf '%s\n' "$fail_result"

if [ "$fail_result" != "OK" ]; then
    echo "ext4_disk fail-stop fixture tool did not report OK" >&2
    exit 1
fi

space_image="$out/space.img"

# A deliberately tiny inode table keeps the allocate-every-inode phase small.
# mke2fs rounds -N up to a multiple of s_inodes_per_group and e2fsprogs
# rejects a non-multiple s_inodes_count, so every inode group is full.
E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
    -N 1000 \
    -O '^has_journal,^64bit,^flex_bg,^orphan_file,^metadata_csum_seed' \
    -d "$root" "$space_image" 15M
e2fsck -fn "$space_image"

space_result=$("$tool" "$space_image" space)
printf '%s\n' "$space_result"

if [ "$space_result" != "OK" ]; then
    echo "ext4_disk space fixture tool did not report OK" >&2
    exit 1
fi

e2fsck -fn "$space_image"

indirect_root="$root/indirect"
mkdir -p "$indirect_root"
dd if=/dev/zero of="$indirect_root/data.bin" bs=1024 count=12 2>/dev/null

indirect_image="$out/indirect.img"

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext2 -b 1024 -I 256 \
    -d "$indirect_root" "$indirect_image" 16M
e2fsck -fn "$indirect_image"

indirect_result=$("$tool" "$indirect_image" indirect)
printf '%s\n' "$indirect_result"

if [ "$indirect_result" != "OK" ]; then
    echo "ext4_disk indirect fixture tool did not report OK" >&2
    exit 1
fi
