#!/bin/sh
set -eu

if [ "$#" -ne 3 ]; then
    echo "usage: $0 INPUT SYMBOL OUTPUT" >&2
    exit 2
fi

input=$1
symbol=$2
output=$3
xxd=${XXD:-xxd}
temporary=$output.tmp
trap 'rm -f "$temporary"' EXIT INT TERM
# The kernel's ELF loader overlays structs on the embedded image, so the
# array must be naturally aligned even on strict-alignment targets.
"$xxd" -i -n "$symbol" "$input" |
    sed '1s/^/__attribute__((aligned(8))) /' > "$temporary"
mv "$temporary" "$output"
