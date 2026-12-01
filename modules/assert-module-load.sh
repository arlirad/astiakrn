#!/bin/sh
# Assert that the module loader reached a verdict for one initrd module.
#
# A log with no `mod: <module> rc=` line means the loader returned before
# logging anything, which is the silent failure #1418 is about. Report that
# condition by name instead of leaving the caller to infer it from a failed
# `grep`.
set -eu

log=${1:?usage: assert-module-load.sh <serial-log> <module-path>}
module=${2:?}

if ! grep -qF "mod: $module rc=" "$log"; then
    printf '%s\n' \
        "missing load line: no 'mod: $module rc=' line in $log;" \
        'the module loader returned without logging a verdict' >&2
    exit 1
fi

if ! grep -qF "mod: $module rc=0" "$log"; then
    printf '%s\n' "module load failed: $module did not report rc=0 in $log" >&2
    grep -F "mod: $module rc=" "$log" >&2 || true
    exit 1
fi
