#!/usr/bin/env bash
# QEMU sun4u smoke test for the SPARC64 bring-up stage.
#
# The image parks in a halt loop after its final marker, so QEMU exits with
# 124 (timeout); the marker assertions are the verification.
set -euo pipefail

PORT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "${PORT_ROOT}/scripts/port-qemu.sh"
port_qemu_load sparc64-sun4u || {
    echo "no QEMU recipe for sparc64-sun4u" >&2
    exit 2
}

PORT_NAME=sparc64
PORT_ARCH=sparc64
PORT_PLATFORM=sun4u
PORT_BOOT=sun4u
PORT_TOOLCHAIN="$PORT_ROOT/cmake/toolchain-sparc64-sun4u.cmake"
PORT_BUILD_DIR="${PORT_BUILD_DIR:-$PORT_ROOT/build-sun4u-sparc64}"
PORT_TARGET=astia_sparc64_bringup
PORT_IMAGE="$PORT_BUILD_DIR/src/$PORT_TARGET"
PORT_LOG="$PORT_BUILD_DIR/qemu-serial.log"
PORT_QEMU="${PORT_QEMU:-qemu-system-sparc64}"
PORT_QEMU_ARGS=(-nographic -no-reboot $PORT_QEMU_MACHINE -m "$PORT_QEMU_MEMORY")
PORT_READELF="${PORT_READELF:-readelf}"
PORT_TIMEOUT="${PORT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

# shellcheck source=port-smoke-common.sh
source "$PORT_ROOT/scripts/port-smoke-common.sh"

port_require_tools
port_configure
port_build
port_run_qemu

# The sun4u UART console writes CRLF; the shared marker helpers match whole
# lines, so normalize the captured log first.
tr -d '\r' < "$PORT_LOG" > "$PORT_LOG.normalized"
mv "$PORT_LOG.normalized" "$PORT_LOG"

port_require_ordered \
    "ASTIA SPARC64 SUN4U BRINGUP: EARLY STAGE" \
    "ASTIA SPARC64 SUN4U BRINGUP: TRAP TABLE" \
    "ASTIA SPARC64 SUN4U BRINGUP: FIRMWARE DELEGATION OK" \
    "ASTIA SPARC64 SUN4U BRINGUP: MMU OK" \
    "ASTIA SPARC64 SUN4U BRINGUP: TIMER TICK OK" \
    "ASTIA SPARC64 SUN4U BRINGUP: WINDOW OK" \
    "ASTIA SPARC64 SUN4U BRINGUP: WINDOW RETURN OK" \
    "ASTIA SPARC64 SUN4U BRINGUP: HALT"

port_require_marker_count "ASTIA SPARC64 SUN4U BRINGUP: TIMER TICK OK" 1
port_require_pattern '^timer: ticks=0000000000000005 interval=00000000000f4240 bad-traps=0000'

port_pass
