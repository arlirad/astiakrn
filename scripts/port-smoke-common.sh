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
#   PORT_LOG          QEMU serial log
#   PORT_QEMU         QEMU binary
#   PORT_QEMU_ARGS    QEMU machine arguments (array, without -kernel)
#   PORT_READELF      readelf binary
#   PORT_TIMEOUT      seconds before QEMU is killed (default 20)
#
# The QEMU exit status may be 0 (clean shutdown) or 124 (the stage parks in
# WFI after its final marker); the marker assertions are the verification.

port_die() {
    printf '%s port smoke: error: %s\n' "${PORT_NAME:-port}" "$*" >&2
    exit 1
}

port_require_tools() {
    local tool
    for tool in "${PORT_CMAKE:-cmake}" "$PORT_QEMU" "$PORT_READELF"; do
        command -v "$tool" >/dev/null 2>&1 ||
            port_die "required tool '$tool' is not available"
    done

    [[ -f "$PORT_TOOLCHAIN" ]] ||
        port_die "missing toolchain file: $PORT_TOOLCHAIN"
}

port_configure() {
    "${PORT_CMAKE:-cmake}" -S "$PORT_ROOT" -B "$PORT_BUILD_DIR" \
        -DCMAKE_TOOLCHAIN_FILE="$PORT_TOOLCHAIN" \
        -DARCH="$PORT_ARCH" \
        -DPLATFORM="$PORT_PLATFORM" \
        -DBOOT="$PORT_BOOT" \
        -DASTIA_BUILD_TESTS=OFF \
        -DCMAKE_BUILD_TYPE=Debug
}

port_build() {
    "${PORT_CMAKE:-cmake}" --build "$PORT_BUILD_DIR" --target "$PORT_TARGET" \
        --parallel

    [[ -f "$PORT_IMAGE" ]] || port_die "build did not produce $PORT_IMAGE"
}

port_run_qemu() {
    PORT_QEMU_STATUS=0
    set +e
    timeout "${PORT_TIMEOUT:-20}" "$PORT_QEMU" "${PORT_QEMU_ARGS[@]}" \
        -kernel "$PORT_IMAGE" >"$PORT_LOG" 2>&1
    PORT_QEMU_STATUS=$?
    set -e

    printf '%s\n' '--- QEMU serial output ---'
    cat "$PORT_LOG"
    printf '%s\n' '--- end QEMU serial output ---'

    [[ "$PORT_QEMU_STATUS" -eq 0 || "$PORT_QEMU_STATUS" -eq 124 ]] ||
        port_die "QEMU exited with status $PORT_QEMU_STATUS"
}

port_require_marker() {
    grep -Fxq "$1" "$PORT_LOG" || port_die "missing marker: $1"
}

port_require_pattern() {
    grep -Eq "$1" "$PORT_LOG" || port_die "missing pattern: $1"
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
    local previous=0 marker line
    for marker in "$@"; do
        line="$(grep -Fxn "$marker" "$PORT_LOG" | head -n 1 | cut -d: -f1)"
        [[ -n "$line" ]] || port_die "missing marker: $marker"
        (( line > previous )) || port_die "marker out of order: $marker"
        previous="$line"
    done
}

port_pass() {
    printf '%s port smoke: PASS\n' "$PORT_NAME"
}
