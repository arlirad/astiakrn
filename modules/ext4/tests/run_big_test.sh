#!/bin/sh
set -eu

tool=${1:?tool path required}
work=${2:-${EXT4_BIG_DIR:-${TMPDIR:-/tmp}/astia-ext4-big}}

mkdir -p "${work}"

img=""
fallback=""
cleanup() {
    if [ -n "${fallback}" ]; then
        rm -f "${img}"
    fi
}
trap cleanup EXIT

# A 17 TiB sparse file exceeds the 16 TiB file-size limit of ext4, so probe
# each candidate directory and use the first filesystem that can hold it.
for candidate in "${work}" "${EXT4_BIG_FALLBACK_DIR:-}" /dev/shm/astia-ext4-big \
                 "${TMPDIR:-/tmp}/astia-ext4-big"; do
    if [ -z "${candidate}" ]; then
        continue
    fi

    mkdir -p "${candidate}"
    probe="${candidate}/big.img"

    if truncate -s 17T "${probe}" 2>"${candidate}/truncate.log"; then
        img="${probe}"
        break
    fi

    rm -f "${probe}"
done

if [ -z "${img}" ]; then
    echo "no candidate filesystem can hold a 17 TiB sparse image" >&2
    exit 1
fi

if [ "${img}" != "${work}/big.img" ]; then
    fallback=1
    echo "17 TiB sparse image unsupported in ${work}; using fallback ${img}"
fi

E2FSPROGS_FAKE_TIME=1700000000 mke2fs -q -F -t ext4 -b 4096 -N 65536 \
    -J size=4 "${img}"

header="${work}/dumpe2fs.txt"
dumpe2fs -h "${img}" >"${header}" 2>/dev/null

field() {
    awk -F: -v key="$1" '
        $1 == key {
            value = $2
            gsub(/[ \t]/, "", value)
            print value
            exit
        }
    ' "${header}"
}

blocks=$(field "Block count")
free_blocks=$(field "Free blocks")
block_size=$(field "Block size")

case "${blocks}" in
'' | *[!0-9]*)
    echo "could not parse block count from dumpe2fs" >&2
    exit 1
    ;;
esac

if [ "${blocks}" -le 4294967296 ]; then
    echo "block count ${blocks} does not exceed 2^32" >&2
    exit 1
fi

if ! grep -q '64bit' "${header}"; then
    echo "64bit feature missing from dumpe2fs header" >&2
    exit 1
fi

echo "big image: blocks=${blocks} (high word $((blocks / 4294967296)))" \
     "free=${free_blocks} block_size=${block_size}"

e2fsck -fn "${img}"

launcher=""
if command -v setarch >/dev/null 2>&1; then
    launcher='setarch -R'
fi

run_tool() {
    if [ -n "${launcher}" ]; then
        # shellcheck disable=SC2086
        ${launcher} "$@"
    else
        "$@"
    fi
}

geometry_log="${work}/geometry.log"
run_tool "${tool}" "${img}" geometry >"${geometry_log}" 2>&1
cat "${geometry_log}"

if ! grep -qx 'OK' "${geometry_log}"; then
    echo "sparse geometry tool did not report OK" >&2
    exit 1
fi

e2fsck -fn "${img}"

mount_log="${work}/mount.log"
run_tool "${tool}" "${img}" mount >"${mount_log}" 2>&1
cat "${mount_log}"

if ! grep -qx 'OK' "${mount_log}"; then
    echo "sparse mount tool did not report OK" >&2
    exit 1
fi

e2fsck -fn "${img}"

expected="${work}/expected.bin"
actual="${work}/large.bin"

python3 - "${expected}" <<'PY'
import sys

with open(sys.argv[1], "wb") as handle:
    handle.write(bytes((index * 37 + 11) & 0xFF for index in range(8192)))
PY

debugfs -R 'cat /bigdir/large.txt' "${img}" >"${actual}" 2>/dev/null

if ! cmp -s "${expected}" "${actual}"; then
    echo "debugfs content of /bigdir/large.txt does not match" >&2
    exit 1
fi

echo "debugfs /bigdir/large.txt: $(wc -c <"${actual}") bytes match"

du -h "${img}"
echo "ext4 big image test passed"
