#!/usr/bin/env bash
set -Eeuo pipefail

die() {
    printf 'aarch64 virt kernel smoke: error: %s\n' "$*" >&2
    exit 1
}

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
. "${root}/scripts/port-qemu.sh"
port_qemu_load aarch64-virt || {
    echo "no QEMU recipe for aarch64-virt" >&2
    exit 2
}
build="${ASTIA_AARCH64_KERNEL_BUILD:-${root}/build/aarch64-virt}"
qemu="${QEMU:-$PORT_QEMU}"
readelf="${READELF:-readelf}"
cmake_bin="${CMAKE:-cmake}"
toolchain="${root}/cmake/toolchain-aarch64-virt.cmake"
timeout_seconds="${ASTIA_AARCH64_VIRT_TIMEOUT:-$PORT_QEMU_TIMEOUT}"

for tool in "$cmake_bin" "$readelf" "$qemu"; do
    command -v "$tool" >/dev/null 2>&1 ||
        die "required tool '$tool' is not available"
done

[[ -f "$toolchain" ]] || die "missing toolchain file: $toolchain"

"$cmake_bin" -S "$root" -B "$build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$toolchain" \
    -DARCH=aarch64 \
    -DPLATFORM=virt \
    -DBOOT=virt \
    -DASTIA_BUILD_TESTS=OFF \
    -DCMAKE_BUILD_TYPE=Debug
"$cmake_bin" --build "$build" --target astia_aarch64_bringup --parallel

image="${build}/src/astia_aarch64_bringup"
[[ -f "$image" ]] || die "build did not produce $image"

header="$("$readelf" -h "$image")"
grep -q 'Class:.*ELF64' <<<"$header" ||
    die "image is not ELF64"
grep -q 'Machine:.*AArch64' <<<"$header" ||
    die "image is not AArch64"
grep -q 'Type:.*EXEC' <<<"$header" ||
    die "image is not a static executable"
entry_address="$(awk '/Entry point address:/ { print $4 }' <<<"$header")"
[[ "$entry_address" =~ ^0x[0-9a-fA-F]+$ ]] ||
    die "cannot parse ELF entry point '$entry_address'"
(( entry_address == 0x40400000 )) ||
    die "unexpected ELF entry point $entry_address"

load_addresses="$("$readelf" -lW "$image" | awk '$1 == "LOAD" { print $4 }')"
[[ -n "$load_addresses" ]] || die "image has no LOAD segments"

first_load="$(head -n 1 <<<"$load_addresses")"
[[ "$first_load" =~ ^0x[0-9a-fA-F]+$ ]] ||
    die "cannot parse first LOAD address '$first_load'"
(( first_load == 0x40400000 )) ||
    die "first LOAD segment is $first_load, not 0x40400000"

while IFS= read -r address; do
    [[ "$address" =~ ^0x[0-9a-fA-F]+$ ]] ||
        die "cannot parse LOAD address '$address'"
    (( address >= 0x40100000 )) ||
        die "LOAD segment $address overlaps the 1 MiB QEMU DTB area"
done <<<"$load_addresses"

symbol_address() {
    local symbol="$1"
    local value
    value="$("$readelf" -sW "$image" |
        awk -v name="$symbol" '$8 == name { print $2; exit }')"
    [[ "$value" =~ ^[0-9a-fA-F]+$ ]] ||
        die "symbol '$symbol' is missing from $image"
    printf '%s\n' "$value"
}

vector_table="$(symbol_address __vector_table)"
vector_table_end="$(symbol_address __vector_table_end)"
brk_probe="$(symbol_address astia_aarch64_brk_probe)"
vector_table_value=$((0x${vector_table}))
vector_table_end_value=$((0x${vector_table_end}))
brk_probe_value=$((0x${brk_probe}))

(( (vector_table_value & 0x7ff) == 0 )) ||
    die "vector table 0x$(printf '%x' "$vector_table_value") is not 2 KiB aligned"
(( vector_table_end_value - vector_table_value == 0x800 )) ||
    die "vector table size is not 0x800 bytes"

check_vector_slot() {
    local name="$1"
    local offset="$2"
    local address
    address="$(symbol_address "$name")"
    (( 0x${address} == vector_table_value + offset )) ||
        die "$name is at 0x${address}, expected vector base + $offset"
}

check_vector_slot __vector_current_el_sp0_sync 0x000
check_vector_slot __vector_current_el_sp0_irq 0x080
check_vector_slot __vector_current_el_sp0_fiq 0x100
check_vector_slot __vector_current_el_sp0_serror 0x180
check_vector_slot __vector_current_el_spx_sync 0x200
check_vector_slot __vector_current_el_spx_irq 0x280
check_vector_slot __vector_current_el_spx_fiq 0x300
check_vector_slot __vector_current_el_spx_serror 0x380
check_vector_slot __vector_lower_el_aarch64_sync 0x400
check_vector_slot __vector_lower_el_aarch64_irq 0x480
check_vector_slot __vector_lower_el_aarch64_fiq 0x500
check_vector_slot __vector_lower_el_aarch64_serror 0x580
check_vector_slot __vector_lower_el_aarch32_sync 0x600
check_vector_slot __vector_lower_el_aarch32_irq 0x680
check_vector_slot __vector_lower_el_aarch32_fiq 0x700
check_vector_slot __vector_lower_el_aarch32_serror 0x780

log="${build}/qemu-smoke.log"
set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE \
    -cpu cortex-a57 \
    -m "$PORT_QEMU_MEMORY" \
    -smp 4 \
    -display none \
    -monitor none \
    -serial stdio \
    -no-reboot \
    -nic none \
    -device rtl8139 \
    -kernel "$image" >"$log" 2>&1
qemu_status=$?
set -e

printf '%s\n' '--- QEMU serial output ---'
cat "$log"
printf '%s\n' '--- end QEMU serial output ---'

[[ "$qemu_status" -eq 0 ]] ||
    die "QEMU exited with status $qemu_status"

grep -Fxq 'ASTIA AARCH64 VIRT BOOT: EARLY STAGE' "$log" ||
    die "early boot banner was not printed"
grep -Fq 'entry-x0: 0x0000000000000000' "$log" ||
    die "unexpected entry x0 value"
grep -Fq 'current-el: 0x1' "$log" ||
    die "production stage did not validate EL1"
grep -Eq '^dtb: address=0x40000000 size=0x[0-9a-f]{8}$' "$log" ||
    die "DTB address/totalsize line is missing or malformed"
dtb_size_hex="$(sed -nE \
    's/^dtb: address=0x40000000 size=0x([0-9a-f]{8})$/\1/p' \
    "$log" | head -n 1)"
[[ "$dtb_size_hex" =~ ^[0-9a-f]{8}$ ]] ||
    die "cannot parse DTB totalsize from serial output"
dtb_size=$((0x${dtb_size_hex}))
(( dtb_size >= 0x100 && dtb_size <= 0x100000 )) ||
    die "DTB totalsize 0x${dtb_size_hex} is outside the 1 MiB window"
grep -Fxq 'memory: base=0x0000000040000000 size=0x0000000010000000' "$log" ||
    die "RAM range was not reported as the expected 256 MiB at 0x40000000"
grep -Fxq 'usable: reserved-excluded=1' "$log" ||
    die "usable RAM was not proven free of reserved and boot-owned ranges"
grep -Fxq 'console: base=0x0000000009000000 size=0x00001000 source=device-tree' \
    "$log" ||
    die "PL011 console was not resolved through /chosen/stdout-path"
grep -Fxq 'console-path: /pl011@9000000' "$log" ||
    die "resolved console path is missing"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: HANDOFF OK' "$log" ||
    die "production boot handoff was not reported"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: MMU ON' "$log" ||
    die "post-MMU marker was not reported"
grep -Fxq 'mmu: mair=0x00000000aa44ff04 tcr=0x0000000200903510' "$log" ||
    die "MAIR_EL1/TCR_EL1 policy line is missing or unexpected"
grep -Eq '^mmu: sctlr=0x[0-9a-f]{16} m=1 c=1 i=1$' "$log" ||
    die "SCTLR_EL1 M/C/I state is missing"
grep -Fxq 'mmu: pl011 write=ok' "$log" ||
    die "post-MMU PL011 write marker is missing"
grep -Eq '^mmu: pl011 read=0x[0-9a-f]{8}$' "$log" ||
    die "post-MMU PL011 read marker is missing"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: PL011 RW OK' "$log" ||
    die "post-MMU PL011 read/write verification was not reported"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: EXCEPTION VECTORS' "$log" ||
    die "exception vector installation was not reported"
vbar_hex="$(sed -nE 's/^exception: vbar=0x([0-9a-f]{16})$/\1/p' "$log" |
    head -n 1)"
[[ "$vbar_hex" =~ ^[0-9a-f]{16}$ ]] ||
    die "VBAR_EL1 diagnostic is missing or malformed"
(( 0x${vbar_hex} == vector_table_value )) ||
    die "VBAR_EL1 was not installed with the vector-table base"
grep -Fxq 'gic: gicd=0x0000000008000000 size=0x00010000' "$log" ||
    die "GICv3 distributor range is missing or unexpected"
grep -Fxq 'gic: gicr=0x00000000080a0000 size=0x00f60000' "$log" ||
    die "GICv3 redistributor range is missing or unexpected"
grep -Fxq 'gic: redistributor=0x00000000080a0000 affinity=0x00000000' "$log" ||
    die "GICv3 boot redistributor was not matched by affinity"
grep -Fxq 'gic: gicd-ctlr=0x00000052' "$log" ||
    die "GICD_CTLR ARE_NS/EnableGrp1NS state is missing or unexpected"
grep -Fxq 'gic: sre=1 dib=1 dfb=1 pmr=0xf0 bpr1=0x3 eoimode=1 igrpen1=1' "$log" ||
    die "GICv3 CPU-interface configuration is missing or unexpected"
grep -Fxq 'gic: self-sgi=0x0000000f' "$log" ||
    die "reserved self-SGI ID is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: GIC READY' "$log" ||
    die "GICv3 initialization did not complete"
grep -Fxq 'smp: discovered=0x00000004' "$log" ||
    die "SMP did not discover four CPUs"
grep -Fxq 'smp: online=0x00000004' "$log" ||
    die "SMP did not bring every CPU online"
grep -Fxq \
    'smp: cpu=0x00000000 mpidr=0x0000000000000000 affinity=0x00000000 gicr=0x00000000080a0000' \
    "$log" || die "boot CPU SMP row is missing or unexpected"
grep -Fxq \
    'smp: cpu=0x00000001 mpidr=0x0000000080000001 affinity=0x00000001 gicr=0x00000000080c0000' \
    "$log" || die "CPU 1 SMP row is missing or unexpected"
grep -Fxq \
    'smp: cpu=0x00000002 mpidr=0x0000000080000002 affinity=0x00000002 gicr=0x00000000080e0000' \
    "$log" || die "CPU 2 SMP row is missing or unexpected"
grep -Fxq \
    'smp: cpu=0x00000003 mpidr=0x0000000080000003 affinity=0x00000003 gicr=0x0000000008100000' \
    "$log" || die "CPU 3 SMP row is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: SMP OK' "$log" ||
    die "secondary CPU bring-up did not complete"
grep -Fxq 'smp: ipi-sent=0x00000003' "$log" ||
    die "SMP IPI send count is missing or unexpected"
grep -Fxq 'smp: ipi-received=0x00000003' "$log" ||
    die "SMP IPI receive count is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: SMP IPI OK' "$log" ||
    die "SMP IPI round-trip did not complete"
awk '
    /ASTIA AARCH64 VIRT BOOT: GIC READY/ { ready = NR }
    /ASTIA AARCH64 VIRT BOOT: SMP OK/ { smp = NR }
    /ASTIA AARCH64 VIRT BOOT: SMP IPI OK/ { ipi = NR }
    /ASTIA AARCH64 VIRT BOOT: LOCAL IRQ REGISTERED/ { registered = NR }
    END { exit !(ready && smp && ipi && registered && ready < smp &&
                 smp < ipi && ipi < registered) }
' "$log" || die "SMP bring-up is not ordered between GIC and local IRQ setup"
grep -Fxq 'gic: local-sgi=0x0000000f' "$log" ||
    die "local self-SGI registration ID is missing or unexpected"
grep -Fxq 'gic: local-timer=0x0000001e' "$log" ||
    die "local timer PPI registration ID is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: LOCAL IRQ REGISTERED' "$log" ||
    die "local IRQ registration marker is missing"
awk '
    /ASTIA AARCH64 VIRT BOOT: GIC READY/ { ready = NR }
    /ASTIA AARCH64 VIRT BOOT: LOCAL IRQ REGISTERED/ { registered = NR }
    /ASTIA AARCH64 VIRT BOOT: IRQ ENABLED/ { enabled = NR }
    END { exit !(ready && registered && enabled && ready < registered &&
                 registered < enabled) }
' "$log" || die "local IRQ registration is not ordered before IRQ enable"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: IRQ ENABLED' "$log" ||
    die "IRQ enable marker is missing"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: IRQ SELF-SGI' "$log" ||
    die "self-SGI trigger marker is missing"
grep -Fxq 'irq: iar=0x0000000f' "$log" ||
    die "IRQ handler did not acknowledge the reserved SGI"
grep -Fxq 'irq: eoi=0x0000000f' "$log" ||
    die "IRQ handler did not write EOIR1 for the reserved SGI"
grep -Fxq 'irq: dir=0x0000000f' "$log" ||
    die "IRQ handler did not deactivate the reserved SGI"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: IRQ HANDLED' "$log" ||
    die "IRQ handler completion marker is missing"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: IRQ RETURNED' "$log" ||
    die "IRQ handler did not return to the interrupted context"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: GIC SELF-SGI OK' "$log" ||
    die "GICv3 self-SGI verification did not complete"
grep -Fxq 'timer: ppi=0x0000001e' "$log" ||
    die "timer PPI ID diagnostic is missing or unexpected"
grep -Fxq 'timer: hz=0x00000064' "$log" ||
    die "timer tick-service frequency is missing or unexpected"
grep -Fxq 'timer: interval-ms=0x0000000a' "$log" ||
    die "timer tick interval is missing or unexpected"
grep -Fxq 'timer: frequency=0x03b9aca0 ticks=0x00098968' "$log" ||
    die "timer frequency/tick interval diagnostic is missing or unexpected"
grep -Eq '^timer: ctl=0x0000000[15] enable=1 imask=0 istatus=[01]$' "$log" ||
    die "timer CNTP_CTL_EL0 state is missing or unexpected"
grep -Fxq 'timer: tick-budget=0x00000005' "$log" ||
    die "timer periodic tick budget diagnostic is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: TIMER ARMED' "$log" ||
    die "timer arm marker is missing"
for irq_line in 'irq: iar=0x0000001e' 'irq: eoi=0x0000001e' \
    'irq: dir=0x0000001e' 'irq: timer=0x0000001e' \
    'ASTIA AARCH64 VIRT BOOT: TIMER HANDLED'; do
    [[ "$(grep -Fxc "$irq_line" "$log")" -eq 10 ]] ||
        die "expected ten '$irq_line' lines"
done
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: TIMER RETURNED' "$log" ||
    die "timer IRQ handler did not return to the interrupted context"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: TIMER TICK OK' "$log" ||
    die "periodic timer tick verification did not complete"
grep -Fxq 'timer: delivered=0x00000005' "$log" ||
    die "first timer window delivered-tick count is missing or unexpected"
grep -Eq '^timer: missed=0x[0-9a-f]{8}$' "$log" ||
    die "timer missed-tick accounting diagnostic is missing or malformed"
awk '
    /ASTIA AARCH64 VIRT BOOT: TIMER ARMED/ {
        armed = NR
        window = 1
        next
    }
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER ARMED/ {
        sched_armed = NR
        window = 2
        next
    }
    /irq: iar=0x0000001e/ {
        if (state != 0) bad = 1
        if (window == 1) {
            if (!first_ack) first_ack = NR
            handled1++
        }
        else if (window == 2) {
            if (!sched_first_ack) sched_first_ack = NR
            handled2++
        }
        else
            bad = 1
        state = 1
        next
    }
    /irq: eoi=0x0000001e/ {
        if (state != 1) bad = 1
        state = 2
        next
    }
    /irq: dir=0x0000001e/ {
        if (state != 2) bad = 1
        state = 3
        next
    }
    /irq: timer=0x0000001e/ {
        if (state != 3) bad = 1
        state = 4
        next
    }
    /ASTIA AARCH64 VIRT BOOT: TIMER HANDLED/ {
        if (state != 4) bad = 1
        if (window == 1)
            last1 = NR
        else if (window == 2)
            last2 = NR
        else
            bad = 1
        state = 0
        next
    }
    /ASTIA AARCH64 VIRT BOOT: TIMER RETURNED/ {
        if (state != 0 || window != 1) bad = 1
        returned = NR
        window = 0
        next
    }
    /ASTIA AARCH64 VIRT BOOT: TIMER TICK OK/ {
        if (state != 0) bad = 1
        tick_ok = NR
        next
    }
    /ASTIA AARCH64 VIRT BOOT: DEADLINE OK/ { deadline = NR; next }
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER TIMER RETURNED/ {
        if (state != 0 || window != 2) bad = 1
        sched_returned = NR
        window = 0
        next
    }
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER OK/ { sched_ok = NR; next }
    /ASTIA AARCH64 VIRT BOOT: EXCEPTION SYNC/ { brk = NR; next }
    END {
        exit !(armed && first_ack && returned && tick_ok && deadline &&
               sched_armed && sched_first_ack && last2 && sched_returned &&
               sched_ok && brk && handled1 == 5 && handled2 == 5 &&
               !bad && state == 0 && armed < first_ack && last1 < returned &&
               returned < tick_ok && tick_ok < deadline &&
               deadline < sched_armed && sched_armed < sched_first_ack &&
               last2 < sched_returned && sched_returned < sched_ok &&
               sched_ok < brk)
    }
' "$log" || die "timer proof markers are out of order"
grep -Fxq 'deadline: capacity=0x00000008' "$log" ||
    die "deadline capacity diagnostic is missing or unexpected"
grep -Fxq 'deadline: scheduled=0x00000003' "$log" ||
    die "deadline scheduled diagnostic is missing or unexpected"
grep -Fxq 'deadline: canceled=0x00000001' "$log" ||
    die "deadline canceled diagnostic is missing or unexpected"
[[ "$(grep -Fxc 'deadline: fired-a=1 fired-b=1 fired-c=0' "$log")" -eq 1 ]] ||
    die "deadline fired proof was not reported exactly once"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: DEADLINE OK' "$log" ||
    die "deadline verification did not complete"
awk '
    /ASTIA AARCH64 VIRT BOOT: TIMER TICK OK/ { tick = NR }
    /ASTIA AARCH64 VIRT BOOT: DEADLINE OK/ { deadline = NR }
    /ASTIA AARCH64 VIRT BOOT: EXCEPTION SYNC/ { brk = NR }
    END {
        exit !(tick && deadline && brk && tick < deadline && deadline < brk)
    }
' "$log" || die "deadline proof markers are out of order"
grep -Fxq 'sched: contexts=0x00000002' "$log" ||
    die "scheduler context count is missing or unexpected"
grep -Fxq 'sched: a=0x00000000' "$log" ||
    die "scheduler context A id is missing or unexpected"
grep -Fxq 'sched: b=0x00000001' "$log" ||
    die "scheduler context B id is missing or unexpected"
grep -Fxq 'sched: sleep-ms=0x00000014' "$log" ||
    die "scheduler sleep interval is missing or unexpected"
grep -Fxq 'sched: timer-window=0x00000005' "$log" ||
    die "scheduler timer window is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: SCHEDULER ARMED' "$log" ||
    die "scheduler arm marker is missing"
[[ "$(grep -Fxc 'sched: A start' "$log")" -eq 1 ]] ||
    die "context A did not start exactly once"
[[ "$(grep -Fxc 'sched: B start' "$log")" -eq 1 ]] ||
    die "context B did not start exactly once"
sched_woke_line="$(grep -E \
    '^sched: A woke now=0x[0-9a-f]{16} deadline=0x[0-9a-f]{16} wake-count=0x00000001$' \
    "$log" | head -n 1)"
[[ -n "$sched_woke_line" ]] ||
    die "context A wake line is missing or unexpected"
sched_now_hex="$(sed -nE 's/^sched: A woke now=0x([0-9a-f]{16}) .*/\1/p' \
    "$log" | head -n 1)"
sched_deadline_hex="$(sed -nE \
    's/^sched: A woke now=0x[0-9a-f]{16} deadline=0x([0-9a-f]{16}) .*/\1/p' \
    "$log" | head -n 1)"
[[ "$sched_now_hex" =~ ^[0-9a-f]{16}$ ]] ||
    die "cannot parse context A wake time"
[[ "$sched_deadline_hex" =~ ^[0-9a-f]{16}$ ]] ||
    die "cannot parse context A deadline"
(( 0x${sched_now_hex} >= 0x${sched_deadline_hex} )) ||
    die "context A resumed before its deadline"
grep -Fxq 'sched: A deadline-met=1' "$log" ||
    die "context A did not report its deadline as met"
grep -Eq '^sched: B loops=0x[0-9a-f]{8}$' "$log" ||
    die "context B loop diagnostic is missing or malformed"
grep -Fxq 'sched: B observed-a-finished=1' "$log" ||
    die "context B did not observe A finishing"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: SCHEDULER TIMER RETURNED' "$log" ||
    die "scheduler timer window did not return"
grep -Fxq 'timer: delivered=0x0000000a' "$log" ||
    die "scheduler timer window delivered-tick count is missing or unexpected"
grep -Fxq 'sched: started=0x00000002' "$log" ||
    die "scheduler started count is missing or unexpected"
grep -Fxq 'sched: retires=0x00000002' "$log" ||
    die "scheduler retire count is missing or unexpected"
grep -Fxq 'sched: sleeps=0x00000001' "$log" ||
    die "scheduler sleep count is missing or unexpected"
grep -Fxq 'sched: wakes=0x00000001' "$log" ||
    die "scheduler wake count is missing or unexpected"
grep -Fxq 'sched: deadline-wakes=0x00000001' "$log" ||
    die "scheduler deadline-wake count is missing or unexpected"
grep -Fxq 'sched: spurious-wakes=0x00000000' "$log" ||
    die "scheduler reported a wake without a deadline"
grep -Fxq 'sched: a-wake=0x00000001 a-deadline-met=1 b-ran-while-a-slept=1' \
    "$log" ||
    die "scheduler sleep/wake proof line is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: SCHEDULER OK' "$log" ||
    die "scheduler verification did not complete"
grep -Fxq \
    'irq: routed=0x0000000b handled=0x0000000b spurious=0x00000000 fatal=0x00000000 handoffs=0x00000005' \
    "$log" ||
    die "generic IRQ routing evidence is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: IRQ ROUTING OK' "$log" ||
    die "generic IRQ routing verification did not complete"
awk '
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER OK/ { sched_ok = NR }
    /ASTIA AARCH64 VIRT BOOT: IRQ ROUTING OK/ { routing = NR }
    /ASTIA AARCH64 VIRT BOOT: EXCEPTION SYNC/ { brk = NR }
    END {
        exit !(sched_ok && routing && brk && sched_ok < routing && routing < brk)
    }
' "$log" || die "generic IRQ routing markers are out of order"
grep -Fxq 'virtio: mmio=0x00000020' "$log" ||
    die "virtio-mmio slot count is missing or unexpected"
grep -Fxq 'virtio: blk=none' "$log" ||
    die "virtio probe should report no block device without a disk"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: VIRTIO PROBE OK' "$log" ||
    die "virtio probe did not complete"
grep -Fxq 'pci: ecam=0x0000004010000000 size=0x10000000' "$log" ||
    die "PCI ECAM window is missing or unexpected"
grep -Fxq 'pci: devices=0x00000002' "$log" ||
    die "PCI enumeration should find the host bridge and the rtl8139"
grep -Fxq 'pci: virtio=0x00000000' "$log" ||
    die "PCI enumeration unexpectedly found a virtio device"
grep -Eq '^pci: intx-line=0x[0-9a-f]{2} intid=0x[0-9a-f]{8} trigger=0x[0-9a-f]{2}$' \
    "$log" || die "PCI INTx line resolution is missing or malformed"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: PCI INTX OK' "$log" ||
    die "PCI INTx SPI route was not delivered"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: PCI ECAM OK' "$log" ||
    die "PCI ECAM enumeration did not complete"
awk '
    /ASTIA AARCH64 VIRT BOOT: IRQ ROUTING OK/ { routing = NR }
    /ASTIA AARCH64 VIRT BOOT: VIRTIO PROBE OK/ { virtio = NR }
    /ASTIA AARCH64 VIRT BOOT: PCI ECAM OK/ { pci = NR }
    /ASTIA AARCH64 VIRT BOOT: EXCEPTION SYNC/ { brk = NR }
    END {
        exit !(routing && virtio && pci && brk && routing < virtio &&
               virtio < pci && pci < brk)
    }
' "$log" || die "probe markers are out of order"
awk '
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER ARMED/ { armed = NR }
    /sched: A start/ { a_start = NR }
    /sched: B start/ { b_start = NR }
    /sched: A woke/ { a_woke = NR }
    /sched: B observed-a-finished=1/ { b_finished = NR }
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER TIMER RETURNED/ { timer_returned = NR }
    /ASTIA AARCH64 VIRT BOOT: SCHEDULER OK/ { ok = NR }
    END {
        exit !(armed && a_start && b_start && a_woke && b_finished &&
               timer_returned && ok && armed < a_start && a_start < b_start &&
               b_start < a_woke && a_woke < timer_returned &&
               b_finished < timer_returned && timer_returned < ok)
    }
' "$log" || die "scheduler proof markers are out of order"
grep -Fxq 'exception: vector=current-el-spx-sync' "$log" ||
    die "synchronous exception did not enter the current-EL SPx slot"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: EXCEPTION SYNC' "$log" ||
    die "synchronous exception marker was not reported"
grep -Fxq 'exception: esr=0x00000000f2001234 ec=0x3c il=1 iss=0x00001234' "$log" ||
    die "BRK64 ESR_EL1 syndrome is missing or unexpected"
grep -Fxq 'exception: brk64 imm=0x1234' "$log" ||
    die "BRK64 immediate was not reported"
elr_hex="$(sed -nE 's/^exception: elr=0x([0-9a-f]{16})$/\1/p' "$log" |
    head -n 1)"
[[ "$elr_hex" =~ ^[0-9a-f]{16}$ ]] ||
    die "ELR_EL1 diagnostic is missing or malformed"
(( 0x${elr_hex} == brk_probe_value )) ||
    die "ELR_EL1 does not point at the deliberate BRK probe"
far_hex="$(sed -nE 's/^exception: far=0x([0-9a-f]{16})$/\1/p' "$log" |
    head -n 1)"
[[ "$far_hex" =~ ^[0-9a-f]{16}$ ]] ||
    die "FAR_EL1 diagnostic is missing or malformed"
[[ "$far_hex" == '5a5a5a5a5a5a5a5a' ]] ||
    die "FAR_EL1 was not captured from the seeded value"
grep -Eq '^exception: spsr=0x[0-9a-f]{16}$' "$log" ||
    die "SPSR_EL1 diagnostic is missing or malformed"
grep -Fq '[PANIC] process unavailable' "$log" ||
    die "panic report did not mark process context unavailable"
grep -Fq '[PANIC] fault vector-kind=4' "$log" ||
    die "panic report did not include the exception vector kind"
grep -Eq '^\[PANIC\]  x0:[[:space:]]+0x[0-9a-f]+' "$log" ||
    die "panic report did not include x0"
grep -Eq '^\[PANIC\]  sp:[[:space:]]+0x[0-9a-f]+' "$log" ||
    die "panic report did not include the interrupted SP"
grep -Fq '[PANIC] stack trace:' "$log" ||
    die "panic report did not include a stack trace"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: EXCEPTION HALT' "$log" ||
    die "synchronous exception did not halt cleanly"

virtio_disk="${build}/virtio-disk.raw"
virtio_log="${build}/qemu-virtio-smoke.log"

dd if=/dev/zero of="$virtio_disk" bs=512 count=8 status=none
printf 'ASTIAVIR' | dd of="$virtio_disk" bs=1 seek=0 conv=notrunc status=none

set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE \
    -cpu cortex-a57 \
    -m "$PORT_QEMU_MEMORY" \
    -smp 4 \
    -display none \
    -monitor none \
    -serial stdio \
    -no-reboot \
    -nic none \
    -drive if=none,file="$virtio_disk",format=raw,id=d0 \
    -device virtio-blk-device,drive=d0 \
    -kernel "$image" >"$virtio_log" 2>&1
virtio_status=$?
set -e

[[ "$virtio_status" -eq 0 ]] ||
    die "virtio QEMU run exited with status $virtio_status"

grep -Eq '^virtio: blk=0x[0-9a-f]{16} capacity=0x0000000000000008$' \
    "$virtio_log" || die "virtio block device was not found"
grep -Fxq 'virtio: sector0=0x4153544941564952' "$virtio_log" ||
    die "virtio block sector 0 did not match the fixture"
grep -Fxq 'virtio: magic=ok' "$virtio_log" ||
    die "virtio block magic check failed"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: VIRTIO PROBE OK' "$virtio_log" ||
    die "virtio block probe did not complete"

pci_log="${build}/qemu-pci-smoke.log"

set +e
timeout "$timeout_seconds" "$qemu" \
    $PORT_QEMU_MACHINE \
    -cpu cortex-a57 \
    -m "$PORT_QEMU_MEMORY" \
    -smp 4 \
    -display none \
    -monitor none \
    -serial stdio \
    -no-reboot \
    -nic none \
    -drive if=none,file="$virtio_disk",format=raw,id=d0 \
    -device virtio-blk-pci,drive=d0 \
    -kernel "$image" >"$pci_log" 2>&1
pci_status=$?
set -e

[[ "$pci_status" -eq 0 ]] ||
    die "PCI QEMU run exited with status $pci_status"

grep -Eq \
    '^pci: bus=0x[0-9a-f]{2} device=0x[0-9a-f]{2} function=0x[0-9a-f] vendor=0x1af4 product=0x1001$' \
    "$pci_log" || die "PCI virtio-blk device was not enumerated"
grep -Fxq 'pci: virtio=0x00000001' "$pci_log" ||
    die "PCI virtio device count is missing or unexpected"
grep -Fxq 'ASTIA AARCH64 VIRT BOOT: PCI ECAM OK' "$pci_log" ||
    die "PCI ECAM enumeration did not complete"

printf '%s\n' 'aarch64 virt kernel smoke: PASS'
