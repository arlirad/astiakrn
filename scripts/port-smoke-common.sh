#!/usr/bin/env bash
# Shared helpers for the architecture port smoke scripts.
#
# A wrapper sets the port variables, sources this file, and calls the
# helpers:
#
#   PORT_ROOT         repository root
#   PORT_NAME         short port name used in messages (armv7, riscv64, ...)
#   PORT_ARCH         ARCH value
#   PORT_PLATFORM     PLATFORM value
#   PORT_BOOT         BOOT value
#   PORT_TOOLCHAIN    toolchain file
#   PORT_BUILD_DIR    build directory
#   PORT_TARGET       CMake target
#   PORT_IMAGE        resulting ELF
#   PORT_LOG          QEMU serial log used for marker assertions
#   PORT_QEMU         QEMU binary
#   PORT_QEMU_ARGS    QEMU machine arguments (array, passed verbatim, without
#                     -kernel)
#   PORT_READELF      readelf binary
#   PORT_TIMEOUT      seconds before QEMU is killed (default 20)
#
# Environment contract (ARCH is upper-cased, e.g. AARCH64):
#   ASTIA_<ARCH>_KERNEL_BUILD   overrides PORT_BUILD_DIR
#   QEMU                       overrides PORT_QEMU
#   ASTIA_<ARCH>_TIMEOUT       overrides PORT_TIMEOUT
#
# The QEMU exit status may be 0 (clean shutdown) or 124 (the stage parks in
# WFI/hlt after its final marker); the marker assertions are the verification.
# Set PORT_QEMU_STRICT_EXIT=1 to reject the timeout status.

# Resolve the documented environment contract.  Wrappers set PORT_* before
# sourcing this file, so the overrides apply here.
if [[ -n "${PORT_ARCH:-}" ]]; then
    _port_arch_upper="${PORT_ARCH^^}"
    _port_build_var="ASTIA_${_port_arch_upper}_KERNEL_BUILD"
    _port_timeout_var="ASTIA_${_port_arch_upper}_TIMEOUT"
    if [[ -n "${!_port_build_var:-}" ]]; then
        PORT_BUILD_DIR="${!_port_build_var}"
    fi
    if [[ -n "${!_port_timeout_var:-}" ]]; then
        PORT_TIMEOUT="${!_port_timeout_var}"
    fi
    PORT_QEMU="${QEMU:-${PORT_QEMU:-qemu-system-${PORT_ARCH}}}"
fi
PORT_TIMEOUT="${PORT_TIMEOUT:-20}"

# Empty-array expansion is safe under `set -u` only when the array exists.
[[ -n "${PORT_QEMU_ARGS+x}" ]] || PORT_QEMU_ARGS=()
[[ -n "${PORT_CMAKE_ARGS+x}" ]] || PORT_CMAKE_ARGS=()

port_die() {
    printf '%s port smoke: error: %s\n' "${PORT_NAME:-port}" "$*" >&2
    exit 1
}

port_require_tools() {
    local tool
    for tool in "${PORT_CMAKE:-cmake}" "$PORT_QEMU" "$PORT_READELF" timeout; do
        command -v "$tool" >/dev/null 2>&1 ||
            port_die "required tool '$tool' is not available"
    done

    [[ -f "$PORT_TOOLCHAIN" ]] ||
        port_die "missing toolchain file: $PORT_TOOLCHAIN"
}

port_configure() {
    local generator=()
    if [[ -n "${PORT_CMAKE_GENERATOR:-}" ]]; then
        generator=(-G "$PORT_CMAKE_GENERATOR")
    fi
    "${PORT_CMAKE:-cmake}" -S "$PORT_ROOT" -B "$PORT_BUILD_DIR" \
        "${generator[@]}" \
        -DCMAKE_TOOLCHAIN_FILE="$PORT_TOOLCHAIN" \
        -DARCH="$PORT_ARCH" \
        -DPLATFORM="$PORT_PLATFORM" \
        -DBOOT="$PORT_BOOT" \
        -DASTIA_BUILD_TESTS=OFF \
        -DCMAKE_BUILD_TYPE=Debug \
        "${PORT_CMAKE_ARGS[@]}"
}

port_build() {
    "${PORT_CMAKE:-cmake}" --build "$PORT_BUILD_DIR" --target "$PORT_TARGET" \
        --parallel

    [[ -f "$PORT_IMAGE" ]] || port_die "build did not produce $PORT_IMAGE"
}

port_run_qemu() {
    local output="${PORT_QEMU_OUTPUT:-$PORT_LOG}"
    PORT_QEMU_STATUS=0
    set +e
    timeout "$PORT_TIMEOUT" "$PORT_QEMU" "${PORT_QEMU_ARGS[@]}" \
        -kernel "$PORT_IMAGE" >"$output" 2>&1
    PORT_QEMU_STATUS=$?
    set -e

    printf '%s\n' '--- QEMU serial output ---'
    cat "$PORT_LOG"
    printf '%s\n' '--- end QEMU serial output ---'

    if [[ "${PORT_QEMU_STRICT_EXIT:-0}" -eq 1 ]]; then
        [[ "$PORT_QEMU_STATUS" -eq 0 ]] ||
            port_die "QEMU exited with status $PORT_QEMU_STATUS"
    else
        [[ "$PORT_QEMU_STATUS" -eq 0 || "$PORT_QEMU_STATUS" -eq 124 ]] ||
            port_die "QEMU exited with status $PORT_QEMU_STATUS"
    fi
}

port_require_marker() {
    grep -Fxq "$1" "$PORT_LOG" || port_die "missing marker: $1"
}

port_require_pattern() {
    grep -Eq "$1" "$PORT_LOG" || port_die "missing pattern: $1"
}

port_reject_marker() {
    if grep -Fxq "$1" "$PORT_LOG"; then
        port_die "unexpected marker: $1"
    fi
}

port_reject_pattern() {
    if grep -Eq "$1" "$PORT_LOG"; then
        port_die "unexpected pattern: $1"
    fi
}

port_require_marker_count() {
    local marker="$1"
    local expected="$2"
    local actual
    actual="$(grep -Fxc "$marker" "$PORT_LOG" || true)"
    [[ "$actual" -eq "$expected" ]] ||
        port_die "marker '$marker' appeared $actual times, expected $expected"
}

# Every argument must appear as a whole line, in this order.
port_require_ordered() {
    local previous=0 marker line matches
    for marker in "$@"; do
        # Capture explicitly: with `set -e`/pipefail a bare command
        # substitution would exit before the diagnostic below.
        if ! matches="$(grep -Fxn "$marker" "$PORT_LOG")"; then
            port_die "missing marker: $marker"
        fi
        line="$(head -n 1 <<<"$matches" | cut -d: -f1)"
        [[ -n "$line" ]] || port_die "missing marker: $marker"
        (( line > previous )) || port_die "marker out of order: $marker"
        previous="$line"
    done
}

port_elf_header() {
    "$PORT_READELF" -h "$PORT_IMAGE"
}

port_require_elf_class() {
    grep -q "Class:.*$1" <<<"$(port_elf_header)" ||
        port_die "image is not ELF class $1"
}

port_require_elf_machine() {
    grep -q "Machine:.*$1" <<<"$(port_elf_header)" ||
        port_die "image is not machine $1"
}

port_require_elf_type() {
    grep -q "Type:.*$1" <<<"$(port_elf_header)" ||
        port_die "image is not ELF type $1"
}

# requires_entry <hex address>
port_require_entry() {
    local expected="$1"
    local entry
    entry="$(awk '/Entry point address:/ { print $4 }' <<<"$(port_elf_header)")"
    [[ "$entry" =~ ^0x[0-9a-fA-F]+$ ]] ||
        port_die "cannot parse ELF entry point '$entry'"
    (( entry == expected )) ||
        port_die "unexpected ELF entry point $entry (expected $expected)"
}

# port_symbol_address <symbol> -- prints the symbol value as hex without 0x.
port_symbol_address() {
    local symbol="$1"
    local value
    value="$("$PORT_READELF" -sW "$PORT_IMAGE" |
        awk -v name="$symbol" '$8 == name { print $2; exit }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        port_die "symbol '$symbol' is missing from $PORT_IMAGE"
    printf '%s\n' "$value"
}

port_pass() {
    printf '%s\n' "${PORT_PASS_MESSAGE:-${PORT_NAME} port smoke: PASS}"
}
