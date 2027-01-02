#!/usr/bin/env bash
# Boot the PSP bring-up image in jpcsp and check its console markers.
#
# jpcsp has no headless mode and no debug UART, so this needs:
#   - an X11 display (DISPLAY set; tested under Xwayland, not under Xvfb),
#   - a jpcsp build with the astia harness patch (Uart4 data writes go to
#     stdout, a write to Uart4+0x40 exits with that code), pointed to by
#     ASTIA_JPCSP_DIR. The patch is scripts/psp/jpcsp/; docs/psp.md has the
#     build steps.
# It is a local script, not part of CI.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

PORT_NAME=psp
PORT_ARCH=mips
PORT_PLATFORM=psp
PORT_BOOT=psp
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-mips-psp.cmake"
PORT_BUILD_DIR="${ASTIA_PSP_KERNEL_BUILD:-${PORT_ROOT}/build/mips-psp}"
PORT_TARGET=astia_psp_bringup
PORT_IMAGE="${PORT_BUILD_DIR}/src/astia_psp_bringup"
PORT_LOG="${PORT_BUILD_DIR}/jpcsp-smoke.log"
PORT_QEMU=java
PORT_READELF="${READELF:-llvm-readelf}"
PORT_TIMEOUT="${ASTIA_PSP_TIMEOUT:-60}"

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

JPCSP_DIR="${ASTIA_JPCSP_DIR:-}"
[[ -n "$JPCSP_DIR" && -f "$JPCSP_DIR/bin/jpcsp.jar" ]] ||
    port_die "set ASTIA_JPCSP_DIR to a patched jpcsp build (bin/jpcsp.jar)"
[[ -n "${DISPLAY:-}" ]] || port_die "jpcsp needs an X11 display (DISPLAY is unset)"

port_require_tools
port_configure
port_build

port_require_elf_class ELF32
port_require_elf_machine MIPS
port_require_entry 0x88000000

kbooti="${PORT_IMAGE}.kbooti"
[[ -f "$kbooti" ]] || port_die "build did not produce $kbooti"

run_dir="${PORT_BUILD_DIR}/jpcsp-run"
rm -rf "$run_dir"
mkdir -p "$run_dir"
cp "$kbooti" "$run_dir/kbooti.bin"
cp "$JPCSP_DIR/Compiler.xml" "$run_dir/"
# Model 0 is the PSP-1000 (01g); later models need a signed IPL.
printf 'emu.model=0\n' > "$run_dir/Settings.properties"
cat > "$run_dir/LogSettings.xml" <<'EOF'
<?xml version="1.0" encoding="UTF-8" ?>
<!DOCTYPE log4j:configuration SYSTEM "log4j.dtd">
<log4j:configuration xmlns:log4j="http://jakarta.apache.org/log4j/">
  <appender name="TxtAppender" class="org.apache.log4j.FileAppender">
    <param name="File" value="log.txt" />
    <param name="Append" value="false" />
    <layout class="org.apache.log4j.PatternLayout">
      <param name="ConversionPattern" value="%d{HH:mm:ss,SSS} %5p %c - %m%n" />
    </layout>
  </appender>
  <logger name="hle.reboot"><level value="info" /></logger>
  <root><level value="warn" /><appender-ref ref="TxtAppender" /></root>
</log4j:configuration>
EOF

classpath="$JPCSP_DIR/bin/jpcsp.jar"
for jar in "$JPCSP_DIR"/lib/lwjgl-3.2.3/*.jar "$JPCSP_DIR"/lib/*.jar; do
    classpath="$classpath:$jar"
done

set +e
(
    cd "$run_dir"
    # No sound device: OpenAL's null backend keeps jpcsp's DMAC+ init alive.
    ALSOFT_DRIVERS=null timeout "$PORT_TIMEOUT" \
        java -Xmx1024m -Xss2m -classpath "$classpath" jpcsp.MainGUI --reboot --run \
        >stdout.txt 2>stderr.txt
)
status=$?
set -e

tr -d '\r' <"$run_dir/stdout.txt" >"$PORT_LOG"
printf '%s\n' '--- jpcsp UART output ---'
cat "$PORT_LOG"
printf '%s\n' '--- end jpcsp UART output ---'

[[ "$status" -ne 124 ]] || port_die "jpcsp timed out after ${PORT_TIMEOUT}s (log: $run_dir/log.txt)"
[[ "$status" -eq 0 ]] || port_die "guest exit status $status (log: $run_dir/log.txt)"

port_require_marker 'ASTIA PSP BOOT: EARLY STAGE'
port_require_pattern '^cp0: prid=0x[0-9a-f]{8} status=0x[0-9a-f]{8} ebase=0x88001000$'
port_require_marker 'ASTIA PSP BOOT: TIMER ARMED'
for tick in 1 2 3 4 5; do
    port_require_pattern "^irq: systimer0 tick=0x0000000${tick}$"
done
port_require_marker 'ASTIA PSP BOOT: TIMER TICK OK'
port_require_marker 'ASTIA PSP BOOT: SYSCALL PROBE'
port_require_marker 'ASTIA PSP BOOT: SYSCALL RETURNED'
port_require_marker 'ASTIA PSP BOOT: HALT'
port_reject_pattern '^exception: FATAL'
port_require_ordered \
    'ASTIA PSP BOOT: EARLY STAGE' \
    'ASTIA PSP BOOT: TIMER TICK OK' \
    'ASTIA PSP BOOT: SYSCALL RETURNED' \
    'ASTIA PSP BOOT: HALT'

port_pass
