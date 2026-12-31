#!/bin/sh
set -eu

base=${EXT4_JOURNAL_DIR:-${TMPDIR:-/tmp}/astia-ext4-journal}
image=${1:-$base/fixture.img}
out=${2:-$base}
tool=${EXT4_JOURNAL_TOOL:?EXT4_JOURNAL_TOOL must name the ext4_journal_unit binary}

mkdir -p "$(dirname "$image")" "$out" "$base"

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT

mkdir -p "$root/etc" "$root/dir"
printf 'read-only ext4 fixture\n' >"$root/etc/known.txt"
printf 'nested\n' >"$root/dir/nested.txt"

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -I 256 \
    -O 'has_journal,^64bit,^flex_bg,^orphan_file,^metadata_csum_seed' \
    -J size=4 -d "$root" "$image" 16M
e2fsck -fn "$image"

printf 'journal replay payload\n' >"$out/expected.bin"
dd if=/dev/zero bs=1 count=$((128 - $(wc -c <"$out/expected.bin"))) \
    >>"$out/expected.bin" 2>/dev/null

check_content() {
    img=$1

    debugfs -R 'cat /etc/known.txt' "$img" 2>/dev/null >"$out/content.bin"
    cmp "$out/content.bin" "$out/expected.bin"

    size=$(debugfs -R 'stat /etc/known.txt' "$img" 2>/dev/null |
        sed -n 's/^.*Size: \([0-9][0-9]*\).*$/\1/p' | head -n 1)

    if [ "$size" != "128" ]; then
        echo "unexpected /etc/known.txt size: ${size:-missing}" >&2
        exit 1
    fi
}

cp "$image" "$out/commit.img"
"$tool" --commit "$out/commit.img" "$out/commit.img"
e2fsck -fn "$out/commit.img"
check_content "$out/commit.img"

cp "$image" "$out/commit-async.img"
"$tool" --commit-async "$out/commit-async.img" "$out/commit-async.img"
e2fsck -fn "$out/commit-async.img"
check_content "$out/commit-async.img"

cp "$image" "$out/crash.img"
"$tool" --crash "$out/crash.img" "$out/crash.img"

dumpe2fs -h "$out/crash.img" >"$out/crash.dumpe2fs" 2>/dev/null || true

if ! grep -q 'needs_recovery' "$out/crash.dumpe2fs"; then
    echo "crash image is missing needs_recovery" >&2
    exit 1
fi

"$tool" --recover "$out/crash.img" "$out/crash.img"
e2fsck -fn "$out/crash.img"

dumpe2fs -h "$out/crash.img" >"$out/recovered.dumpe2fs" 2>/dev/null || true

if grep -q 'needs_recovery' "$out/recovered.dumpe2fs"; then
    echo "recovered image still needs recovery" >&2
    exit 1
fi

check_content "$out/crash.img"

# A failed checkpoint must poison the volume: writes and sync fail, reads do
# not.  The image deliberately keeps its recovery state, so no e2fsck here.
cp "$image" "$out/commit-fail.img"
"$tool" --commit-fail "$out/commit-fail.img" "$out/commit-fail.img"

cp "$image" "$out/revoke.img"
"$tool" --revoke-reset "$out/revoke.img" "$out/revoke.img"

# A deferred transaction must refuse to auto-commit instead of committing the
# first half of an operation; the unguarded pass then proves the same staged
# blocks do reach their home locations through auto-commit and commit.
cp "$image" "$out/defer.img"
"$tool" --defer "$out/defer.img" "$out/defer.img"
e2fsck -fn "$out/defer.img"

# Completed operations share one open transaction; aborting a later operation
# rolls back only its own staged blocks, and sync checkpoints the latest value.
cp "$image" "$out/defer-ops.img"
"$tool" --defer-ops "$out/defer-ops.img" "$out/defer-ops.img"
e2fsck -fn "$out/defer-ops.img"
