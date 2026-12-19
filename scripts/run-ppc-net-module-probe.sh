#!/usr/bin/env bash
# Probe the ppc32 network module path on QEMU ppce500.
#
# Boots the generic ppc32 kernel with an initrd that carries the net stack
# modules (eth, ip, udp, tcp) and the rtl8139 driver, and the rtl8139 PCI
# function attached, then dumps the serial log facts: PCI enumeration of the
# NIC, module load verdicts and eth0 bring-up.
#
# The kernel loads every `mod/*.km` in the initrd at boot (there is no
# `mod/boot` split in this image, so userspace keeps none of them).  The
# freestanding init only writes one line and yields; module load and PCI
# enumeration happen before it runs.
#
# Usage: scripts/run-ppc-net-module-probe.sh [--build]
#   --build   build astiakrn and the five module targets first.
# Environment: ASTIA_PPC_KERNEL_BUILD (default <kernel>/build/ppc-generic),
#              QEMU, ASTIA_PPC_TIMEOUT (seconds, default 25).
set -Eeuo pipefail

PORT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ASTIA_PPC_KERNEL_BUILD:-${PORT_ROOT}/build/ppc-generic}"
QEMU="${QEMU:-qemu-system-ppc}"
TIMEOUT="${ASTIA_PPC_TIMEOUT:-25}"
CMAKE="${CMAKE:-cmake}"

if [[ "${1:-}" == "--build" ]]; then
    "${CMAKE}" --build "${BUILD_DIR}" --target astiakrn \
        rtl8139_module eth_module ip_module udp_module tcp_module
fi

KERNEL="${BUILD_DIR}/src/astiakrn"
[[ -f "${KERNEL}" ]] || { echo "missing kernel image: ${KERNEL}" >&2; exit 1; }

MODULE_DIRS=(eth ip udp tcp rtl8139)
for name in "${MODULE_DIRS[@]}"; do
    [[ -f "${BUILD_DIR}/modules/${name}/${name}.km" ]] ||
        { echo "missing module: ${BUILD_DIR}/modules/${name}/${name}.km" >&2; exit 1; }
done

for tool in clang cpio; do
    command -v "${tool}" >/dev/null 2>&1 ||
        { echo "required tool '${tool}' is not available" >&2; exit 1; }
done

work="${BUILD_DIR}/ppc-net-module-probe"
rm -rf "${work}"
mkdir -p "${work}/root/sbin" "${work}/root/mod" "${work}/root/dev" "${work}/root/tmp"

# Minimal freestanding init: one AIO write, then yield forever so the kernel
# (and any async driver probe) keeps running until the timeout.
cat >"${work}/init.S" <<'EOF'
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

cat >"${work}/init.c" <<'EOF'
#include <astia/api/aio.h>
#include <astia/api/netlink.h>
#include <astia/api/syscalls.h>

/* The freestanding image links no libc; aggregate zero-initialisation makes
 * clang emit these even with -fno-builtin. */
void* memset(void* destination, int value, unsigned long length) {
    unsigned char* bytes = destination;

    for (unsigned long index = 0; index < length; ++index)
        bytes[index] = (unsigned char) value;

    return destination;
}

void* memcpy(void* destination, const void* source, unsigned long length) {
    unsigned char*       out = destination;
    const unsigned char* in  = source;

    for (unsigned long index = 0; index < length; ++index)
        out[index] = in[index];

    return destination;
}

static astia_rings* ring;

/* One SQE at a time: claim, fill, submit, wait for its CQE. */
static astia_sqe* claim(uint32_t op) {
    astia_sqe* sqe = astia_sqe_slot(ring);

    if (sqe == 0)
        return 0;

    sqe->op        = op;
    sqe->flags     = 0;
    sqe->fd        = -1;
    sqe->op_flags  = 0;
    sqe->offset    = 0;
    sqe->address   = 0;
    sqe->length    = 0;
    sqe->aux       = 0;
    sqe->user_data = 0;

    return sqe;
}

static long complete(void) {
    astia_sq_publish(ring, 1);

    if (astia_io_submit(ring, 1) < 0)
        return -1;

    astia_cqe* cqe = 0;

    while ((cqe = astia_cq_peek(ring)) == 0)
        astia_yield();

    const long result = cqe->result;

    astia_cq_consume(ring, 1);

    return result;
}

static long say(const char* text, unsigned long length) {
    astia_sqe* sqe = claim(OP_WRITE);

    if (sqe == 0)
        return -1;

    sqe->fd      = 1;
    sqe->address = (uint64_t) (uintptr_t) text;
    sqe->length  = (uint32_t) length;

    return complete();
}

static int same_name(const char* left, const char* right) {
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }

    return *left == *right;
}

/* Dump links over the netlink control socket, the interface netctl will use.
 * Returns 0 with *flags holding eth0's ASTIA_NL_LINK_* flags, -1 when eth0 is
 * not in the dump, or a negative stage code when the control path failed. */
static int query_eth0(unsigned* flags) {
    astia_sqe* sqe = claim(OP_SOCKET);

    if (sqe == 0)
        return -10;

    sqe->fd       = AF_NETLINK;
    sqe->op_flags = SOCK_DGRAM;

    const long fd = complete();

    if (fd < 0)
        return -11;

    astia_nlmsghdr request = {0};

    request.length = sizeof request;
    request.type   = ASTIA_NL_GETLINK;
    request.seq    = 1;

    astia_sockaddr destination = {0};

    destination.family = AF_NETLINK;

    sqe = claim(OP_SENDTO);

    if (sqe == 0)
        return -12;

    sqe->fd      = (int32_t) fd;
    sqe->offset  = (uint64_t) (uintptr_t) &destination;
    sqe->address = (uint64_t) (uintptr_t) &request;
    sqe->length  = sizeof request;

    if (complete() < 0)
        return -13;

    int present = 0;

    *flags = 0;

    for (;;) {
        static unsigned char reply[512];
        astia_sockaddr       source = {0};

        sqe = claim(OP_RECVFROM);

        if (sqe == 0)
            return -14;

        sqe->fd      = (int32_t) fd;
        sqe->offset  = (uint64_t) (uintptr_t) &source;
        sqe->address = (uint64_t) (uintptr_t) reply;
        sqe->length  = sizeof reply;

        const long received = complete();

        if (received < (long) sizeof(astia_nlmsghdr))
            return -15;

        const astia_nlmsghdr* header = (const astia_nlmsghdr*) reply;

        /* Never trust the header's own length past what was received, and
         * only rows of the reply to our request. */
        if (header->length < sizeof *header ||
            header->length > (unsigned long) received || header->seq != request.seq)
            return -17;

        if (header->type == ASTIA_NLMSG_DONE)
            break;

        if (header->type == ASTIA_NLMSG_ERROR)
            return -16;

        if (header->type == ASTIA_NL_GETLINK &&
            header->length >= sizeof *header + sizeof(astia_nl_link)) {
            const astia_nl_link* row =
                (const astia_nl_link*) (reply + sizeof *header);

            if (same_name(row->name, "eth0")) {
                present = 1;
                *flags  = row->flags;
            }
        }
    }

    sqe = claim(OP_CLOSE);

    if (sqe != 0) {
        sqe->fd = (int32_t) fd;
        (void) complete();
    }

    return present ? 0 : -1;
}

void init_main(unsigned long* stack) {
    (void) stack;

    static const char running[] = "ppc net probe: init running\n";
    static const char missing[] = "ppc net probe: eth0 missing\n";
    static const char down[]    = "ppc net probe: eth0 down\n";
    static const char up[]      = "ppc net probe: eth0 up\n";

    if (astia_io_setup(16, 0, &ring) < 0)
        astia_exit(1);

    (void) say(running, sizeof running - 1);

    unsigned flags = 0;

    if (query_eth0(&flags) != 0) {
        (void) say(missing, sizeof missing - 1);
        astia_exit(2);
    }

    if ((flags & (ASTIA_NL_LINK_UP | ASTIA_NL_LINK_ADMIN_UP)) !=
        (ASTIA_NL_LINK_UP | ASTIA_NL_LINK_ADMIN_UP)) {
        (void) say(down, sizeof down - 1);
        astia_exit(3);
    }

    (void) say(up, sizeof up - 1);

    for (;;)
        astia_yield();
}
EOF

cat >"${work}/init.ld" <<'EOF'
ENTRY(_start)
SECTIONS
{
    . = 0x20000000;
    .text   : { *(.text .text.*) }
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data   : { *(.data .data.*) *(.sdata .sdata.*) *(.got .got.*) }
    .bss    : { *(.bss .bss.*) *(.sbss .sbss.*) *(.tbss .tbss.*) *(COMMON) }
}
EOF

compile=(
    --target=powerpc-unknown-eabi -m32 -mbig-endian -mno-altivec -mno-vsx
    -ffreestanding -fno-builtin -fno-pic -fno-pie -O2
    -I"${PORT_ROOT}/include" -I"${PORT_ROOT}/include/arch/ppc"
)
clang "${compile[@]}" -c "${work}/init.S" -o "${work}/init_start.o"
clang "${compile[@]}" -c "${work}/init.c" -o "${work}/init.o"
clang --target=powerpc-unknown-eabi -m32 -mbig-endian -fuse-ld=lld \
    -nostdlib -static -no-pie -Wl,-T,"${work}/init.ld" -Wl,-z,max-page-size=4096 \
    -o "${work}/root/sbin/init" "${work}/init_start.o" "${work}/init.o"

# Kernel module load order: protocol stack first, the NIC driver last, so its
# undefined symbols resolve against the already-loaded modules.
for name in "${MODULE_DIRS[@]}"; do
    cp "${BUILD_DIR}/modules/${name}/${name}.km" "${work}/root/mod/${name}.km"
done

(
    cd "${work}/root"
    printf "%s\\n" sbin sbin/init mod mod/eth.km mod/ip.km mod/udp.km mod/tcp.km \
        mod/rtl8139.km dev tmp | cpio -o --format=newc --quiet >"${work}/initrd.cpio"
)

serial="${work}/serial.log"

# Exactly the VM device line from /vid/vm/astia.ppc32/run, minus stdio serial.
set +e
timeout --foreground -k 5 "${TIMEOUT}" "${QEMU}" \
    -machine ppce500 -m 128M \
    -device rtl8139,netdev=net0 \
    -netdev user,id=net0,hostfwd=tcp::2206-:22 \
    -nic none \
    -display none -monitor none -no-reboot \
    -serial "file:${serial}" \
    -kernel "${KERNEL}" \
    -initrd "${work}/initrd.cpio"
status=$?
set -e

echo "qemu exit status: ${status} (124 is the timeout kill)"
echo "serial log: ${serial}"

echo "== pci =="
grep -iE 'pci|8139|10ec' "${serial}" || echo "(no pci lines)"
echo "== modules =="
grep -E '^mod(:|ule |rd_logs)|mod: .*rc=|\.km' "${serial}" || echo "(no module lines)"

missing=0
for expected in eth ip udp tcp rtl8139; do
    if ! grep -q "mod: mod/${expected}.km rc=0" "${serial}"; then
        echo "probe: FAIL - ${expected}.km did not load" >&2
        missing=1
    fi
done
if [ "${missing}" -ne 0 ]; then
    echo "probe: FAIL - missing net modules (see above)" >&2
    exit 1
fi
echo "probe: all net modules loaded"
echo "== net/eth =="
grep -iE 'eth[0-9]|netdev|rtl8139|net:|ppc net probe' "${serial}" || echo "(no net lines)"

# eth0 must have the ethernet link attached and be reported up (carrier +
# admin) through the netlink dump the probe's init performs.  The kernel logs
# the attach; the dump is the control path netctl will drive, so a silent
# bind failure cannot pass.
missing=0
for expected in \
    'net: eth0 attached flags=0x3' \
    'ppc net probe: eth0 up'; do
    if ! grep -Fq "${expected}" "${serial}"; then
        echo "probe: FAIL - serial log lacks '${expected}'" >&2
        missing=1
    fi
done
if [ "${missing}" -ne 0 ]; then
    echo "probe: FAIL - eth0 did not come up (see above)" >&2
    exit 1
fi
echo "probe: eth0 attached and up via netlink"
echo "== errors =="
grep -iE 'error|failed|panic|fault|rejected' "${serial}" || echo "(no error lines)"
echo "== tail =="
tail -40 "${serial}"
