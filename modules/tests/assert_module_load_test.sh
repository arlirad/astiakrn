#!/bin/sh
# Self-test for modules/assert-module-load.sh. The module QEMU tests must fail
# with a named message when the loader never wrote an `rc=` line, not merely
# with a failed pattern match.
set -eu

helper=${1:?usage: assert_module_load_test.sh <assert-module-load.sh>}
tmp=${TMPDIR:-/tmp}/astia-module-load-selftest.$$
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

mkdir -p "$tmp"

cat > "$tmp/no-verdict.log" <<'EOF'
[    0.000000  INFO] mod: initrd: mod/tcp.km
EOF

if sh "$helper" "$tmp/no-verdict.log" mod/tcp.km 2> "$tmp/no-verdict.err"; then
    printf '%s\n' 'assert-module-load.sh accepted a log without an rc= line' >&2
    exit 1
fi

if ! grep -qF 'missing load line' "$tmp/no-verdict.err"; then
    printf '%s\n' 'assert-module-load.sh did not name the missing load line' >&2
    cat "$tmp/no-verdict.err" >&2
    exit 1
fi

cat > "$tmp/failed.log" <<'EOF'
[    0.000000  INFO] mod: mod/tcp.km rc=-8
EOF

if sh "$helper" "$tmp/failed.log" mod/tcp.km 2> "$tmp/failed.err"; then
    printf '%s\n' 'assert-module-load.sh accepted a non-zero rc' >&2
    exit 1
fi

if ! grep -qF 'module load failed' "$tmp/failed.err"; then
    printf '%s\n' 'assert-module-load.sh did not report the failed load' >&2
    cat "$tmp/failed.err" >&2
    exit 1
fi

cat > "$tmp/loaded.log" <<'EOF'
[    0.000000  INFO] mod: mod/tcp.km rc=0
EOF

sh "$helper" "$tmp/loaded.log" mod/tcp.km
