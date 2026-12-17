#!/usr/bin/env bash
# Boot the generic ppc32 kernel on QEMU ppce500 into a freestanding /sbin/init
# and stop at the stage-1 boundary: the ELF32 big-endian executable is accepted,
# the user stack is built, and context_prepare_user reports that ring-3 entry
# is not implemented yet.  User-mode entry itself belongs to a later stage, so
# the boundary line is the assertion, not a launched init.
#
# QEMU's ppce500 machine publishes -initrd through /chosen/linux,initrd-start
# and linux,initrd-end, which is exactly the handoff the FDT parser consumes;
# no patched DTB or loader device is needed.  The initrd lives at 64 MiB, below
# the kernel's 96 MiB heap window.
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

PORT_NAME=ppc-generic
PORT_ARCH=ppc
PORT_PLATFORM=e500
PORT_BOOT=virt
PORT_TOOLCHAIN="${PORT_ROOT}/cmake/toolchain-ppc-e500.cmake"
PORT_BUILD_DIR="${ASTIA_PPC_KERNEL_BUILD:-${PORT_ROOT}/build/ppc-generic}"
PORT_TARGET=astiakrn
PORT_IMAGE="${PORT_BUILD_DIR}/src/astiakrn"
PORT_READELF="${READELF:-readelf}"
PORT_QEMU="${QEMU:-qemu-system-ppc}"
PORT_TIMEOUT="${ASTIA_PPC_TIMEOUT:-30}"
PORT_CMAKE="${CMAKE:-cmake}"
PORT_CMAKE_GENERATOR=Ninja
PORT_CMAKE_ARGS=(-DASTIA_PPC_GENERIC=ON)
PORT_QEMU_ARGS=(
    -M ppce500
    -m 128M
    -display none
    -monitor none
    -no-reboot
    -nic none
)
PORT_PASS_MESSAGE='ppc generic stage-1 smoke: ok'
PORT_QEMU_STRICT_EXIT=0

# shellcheck source=port-smoke-common.sh
source "${PORT_ROOT}/scripts/port-smoke-common.sh"

port_require_tools
for tool in clang cpio; do
    command -v "$tool" >/dev/null 2>&1 ||
        port_die "required tool '$tool' is not available"
done

port_configure
port_build

port_require_elf_class ELF32
port_require_elf_machine PowerPC
port_require_elf_type EXEC

work="$PORT_BUILD_DIR/ppc-generic-smoke"
rm -rf "$work"
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/root/sbin" "$work/root/dev" "$work/root/tmp"

# Minimal freestanding init, no libc.  _start forwards the kernel's initial
# stack (argc at 0(r1)) to init_main, which submits one AIO write to stdout and
# then exits with the completion status.  Syscalls use the ppc32 EABI trap:
# r0 = number, r3..r8 = arguments, result in r3.
cat >"$work/init.S" <<'EOF'
    .text
    .globl _start
    .type _start, @function
_start:
    mr   3, 1
    stwu 1, -32(1)
    bl   init_main
    li   0, 8          # SYS_EXIT
    li   3, 1
    sc
1:  b    1b
    .size _start, . - _start
EOF

cat >"$work/init.c" <<'EOF'
#include <astia/api/aio.h>

#define STDOUT_FD 1

static astia_sqe* claim_write(astia_rings* ring, uint64_t address, uint32_t length,
                             uint64_t tag) {
    astia_sqe* sqe = astia_sqe_slot(ring);
    if (sqe == 0)
        return 0;

    sqe->op        = OP_WRITE;
    sqe->flags     = 0;
    sqe->fd        = STDOUT_FD;
    sqe->op_flags  = 0;
    sqe->offset    = 0;
    sqe->address   = address;
    sqe->length    = length;
    sqe->aux       = 0;
    sqe->user_data = tag;

    return sqe;
}

void init_main(unsigned long* initial_stack) {
    const unsigned long argc = initial_stack[0];
    static const char greeting[] = "hello from ppc32 init\n";

    astia_rings* ring = 0;
    if (astia_io_setup(16, 0, &ring) < 0)
        astia_exit(1);

    if (claim_write(ring, (uint64_t) (uintptr_t) greeting, sizeof greeting - 1,
                    argc + 0x5a) == 0)
        astia_exit(2);

    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0)
        astia_exit(3);

    astia_cqe* cqe = 0;
    while ((cqe = astia_cq_peek(ring)) == 0)
        astia_yield();

    const int32_t result = cqe->result;
    astia_cq_consume(ring, 1);
    (void) astia_io_destroy(ring);
    astia_exit(result < 0 ? 4 : 0);
}
EOF

# The image base is the ppc32 user layout's image_base (0x20000000).
cat >"$work/init.ld" <<'EOF'
ENTRY(_start)
SECTIONS
{
    . = 0x20000000;
    .text   : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data   : { *(.data .data.*) }
    .bss    : { *(.bss .bss.*) *(COMMON) }
}
EOF

compile=(
    --target=powerpc-unknown-eabi -m32 -mbig-endian -mno-altivec -mno-vsx
    -ffreestanding -fno-builtin -fno-pic -fno-pie -O2
    -I"${PORT_ROOT}/include" -I"${PORT_ROOT}/include/arch/ppc"
)
clang "${compile[@]}" -c "$work/init.S" -o "$work/init_start.o"
clang "${compile[@]}" -c "$work/init.c" -o "$work/init.o"
clang --target=powerpc-unknown-eabi -m32 -mbig-endian -fuse-ld=lld \
    -nostdlib -static -no-pie -Wl,-T,"$work/init.ld" -Wl,-z,max-page-size=4096 \
    -o "$work/root/sbin/init" "$work/init_start.o" "$work/init.o"

header="$("$PORT_READELF" -h "$work/root/sbin/init")"
grep -q 'Class:.*ELF32' <<<"$header" || port_die "fixture is not ELF32"
grep -q 'Data:.*big endian' <<<"$header" || port_die "fixture is not big-endian"
grep -q 'Machine:.*PowerPC' <<<"$header" || port_die "fixture is not PowerPC"
grep -q 'Type:.*EXEC' <<<"$header" || port_die "fixture is not a static executable"

(
    cd "$work/root"
    find . -print | cpio -o --format=newc --quiet >"$work/initrd.cpio"
)

PORT_LOG="$work/serial.log"
PORT_QEMU_OUTPUT="$work/qemu.log"
PORT_QEMU_ARGS+=(-serial "file:$work/serial.log" -initrd "$work/initrd.cpio")

port_run_qemu

# The FDT handoff reaches boot_info and the initrd VFS mounts it.
port_require_pattern '^initrd: base=0x[0-9a-f]+ size=0x[0-9a-f]+$'
port_require_pattern 'fs::initrd: raw container,'
# The kernel opened /sbin/init, accepted the ELF32 executable, built the user
# stack, and stopped at the arch user-context hook (stage-1 boundary).
port_require_pattern 'arch: ppc: user context entry not implemented'
port_require_pattern 'core: unable to launch init path=/sbin/init'
port_reject_pattern 'init launched pid='

port_pass
