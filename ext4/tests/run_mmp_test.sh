#!/bin/sh
set -eu

tool=${1:?tool path required}
work=${2:-${EXT4_MMP_DIR:-${TMPDIR:-/tmp}/astia-ext4-mmp}}

rm -rf "${work}"
mkdir -p "${work}"

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT

mkdir -p "$root/etc"
printf 'mmp fixture\n' >"$root/etc/known.txt"

launcher=${EXT4_MMP_VFS_LAUNCHER:-}
if [ -z "$launcher" ] && command -v setarch >/dev/null 2>&1; then
    launcher='setarch -R'
fi

run_tool() {
    if [ -n "$launcher" ]; then
        $launcher "$tool" "$@"
    else
        "$tool" "$@"
    fi
}

fixture=${work}/mmp.img
output=${work}/mmp-out.img
log=${work}/mmp.log

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 1024 -O mmp \
    -d "$root" "$fixture" 16M
e2fsck -fn "$fixture"

header=$(dumpe2fs -h "$fixture" 2>/dev/null)
features=$(printf '%s\n' "$header" | sed -n 's/^Filesystem features: *//p')
printf '%s\n' "$features"

if ! printf '%s\n' "$features" |
    grep -Eq '(^|[[:space:]])mmp([[:space:]]|$)'; then
    echo "mmp feature missing from the fixture" >&2
    exit 1
fi

mmp_block=$(printf '%s\n' "$header" | sed -n 's/^MMP block number: *//p')
printf 'mmp block number: %s\n' "$mmp_block"

if [ -z "$mmp_block" ]; then
    echo "fixture does not advertise an mmp block" >&2
    exit 1
fi

run_tool "$fixture" "$output" normal >"$log" 2>&1
cat "$log"

if ! grep -qx 'OK' "$log"; then
    echo "ext4 mmp read-write mount did not report OK" >&2
    exit 1
fi

e2fsck -fn "$output"

if dumpe2fs -h "$output" 2>/dev/null | grep -q 'needs_recovery'; then
    echo "mmp output still needs recovery" >&2
    exit 1
fi

run_tool "$output" "${work}/unused-dump.img" mmp-dump >"${work}/dump.log" 2>&1
cat "${work}/dump.log"

if ! grep -qx 'OK' "${work}/dump.log"; then
    echo "mmp dump failed after unmount" >&2
    exit 1
fi

if ! grep -q 'MMP_MAGIC 0x004d4d50' "${work}/dump.log" ||
    ! grep -q 'MMP_SEQUENCE 0xff4d4d50' "${work}/dump.log" ||
    ! grep -q 'MMP_CHECKSUM ok' "${work}/dump.log"; then
    echo "mmp block was not released cleanly" >&2
    exit 1
fi

unmounted_seq=$(dumpe2fs -h "$output" 2>/dev/null |
    sed -n 's/^[[:space:]]*mmp_sequence: *//p')
printf 'unmounted mmp sequence: %s\n' "$unmounted_seq"

if [ "$unmounted_seq" != "0xff4d4d50" ]; then
    echo "dumpe2fs does not see a clean mmp sequence after unmount" >&2
    exit 1
fi

if ! dumpe2fs -h "$output" 2>/dev/null | grep -q 'mmp_node_name: astia'; then
    echo "unmounted mmp block is not stamped with the astia node name" >&2
    exit 1
fi

active=${work}/mmp-active.img
run_tool "$fixture" "$active" mmp-active >"${work}/active.log" 2>&1
cat "${work}/active.log"

if ! grep -qx 'OK' "${work}/active.log"; then
    echo "could not write the foreign active mmp block" >&2
    exit 1
fi

run_tool "$active" "${work}/unused-active.img" mmp-dump >"${work}/active-dump.log" 2>&1
cat "${work}/active-dump.log"

if ! grep -q 'MMP_SEQUENCE 0x12345678' "${work}/active-dump.log" ||
    ! grep -q 'MMP_TIME 0' "${work}/active-dump.log" ||
    ! grep -q 'MMP_CHECKSUM ok' "${work}/active-dump.log"; then
    echo "foreign active mmp block is not valid" >&2
    exit 1
fi

cp "$active" "${work}/mmp-active-copy.img"

if run_tool "$active" "${work}/mmp-rejected.img" normal \
    >"${work}/active-reject.log" 2>&1; then
    cat "${work}/active-reject.log"
    echo "mount accepted a foreign active mmp writer" >&2
    exit 1
fi

cat "${work}/active-reject.log"

if ! cmp -s "$active" "${work}/mmp-active-copy.img"; then
    echo "the refused mount modified the image" >&2
    exit 1
fi

clean=${work}/mmp-clean.img
run_tool "${work}/mmp-active-copy.img" "$clean" mmp-clean \
    >"${work}/clean.log" 2>&1
cat "${work}/clean.log"

if ! grep -qx 'OK' "${work}/clean.log"; then
    echo "could not write the clean mmp block" >&2
    exit 1
fi

clean_out=${work}/mmp-clean-out.img
run_tool "$clean" "$clean_out" normal >"${work}/clean-mount.log" 2>&1
cat "${work}/clean-mount.log"

if ! grep -qx 'OK' "${work}/clean-mount.log"; then
    echo "mount did not recover after the mmp block was cleaned" >&2
    exit 1
fi

e2fsck -fn "$clean_out"

run_tool "$clean_out" "${work}/unused-clean.img" mmp-dump \
    >"${work}/clean-dump.log" 2>&1
cat "${work}/clean-dump.log"

if ! grep -q 'MMP_SEQUENCE 0xff4d4d50' "${work}/clean-dump.log" ||
    ! grep -q 'MMP_CHECKSUM ok' "${work}/clean-dump.log"; then
    echo "mmp block is not clean after the second unmount" >&2
    exit 1
fi

printf 'ext4 mmp image test passed\n'
