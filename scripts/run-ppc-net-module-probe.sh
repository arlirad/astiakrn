#!/usr/bin/env bash
# Probe the ppc32 network module path on QEMU ppce500.
#
# Boots the generic ppc32 kernel with an initrd that carries the net stack
# modules (eth, ip, udp, tcp) and the rtl8139 driver, and the rtl8139 PCI
# function attached, then dumps the serial log facts: PCI enumeration of the
# NIC, module load verdicts and eth0 bring-up.
#
# The init goes one step past bring-up: it reads eth0 over netlink, assigns
# 10.0.2.15/24 and the 10.0.2.2 gateway, reads them back with GETADDR, and
# sends one UDP datagram to 10.0.2.2:9 through the QEMU user net.  The rtl8139
# interrupt path logs its first TX completion, so the serial log proves the
# NIC asserted INTx and it reached the driver through the MPIC.
#
# It then runs the SSH topology without sshd: the init listens on TCP port 22
# and this script connects to QEMU's hostfwd on 127.0.0.1:2206, sends one
# line, and requires the guest's marker reply.  Both sides are asserted - the
# serial log must show the accepted connection, the received payload and the
# sent reply, and the host client must read the marker - so a one-way TCP
# path or a silent listener fails the probe.
#
# The kernel loads every `mod/*.km` in the initrd at boot (there is no
# `mod/boot` split in this image, so userspace keeps none of them).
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
module_files=()
for name in "${MODULE_DIRS[@]}"; do
    module=$(find "${BUILD_DIR}/modules/${name}" -name "${name}.km" -print -quit 2>/dev/null || true)
    [[ -n "$module" && -f "$module" ]] ||
        { echo "missing module: ${BUILD_DIR}/modules/${name}/${name}.km" >&2; exit 1; }
    module_files+=("$module")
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

enum { netlink_reply_capacity = 512 };

/* One bounded reply buffer shared by every netlink dump: the probe init is
 * single-threaded, and keeping the capacity in one place makes it checkable
 * against the largest row the probe parses. */
static unsigned char netlink_reply[netlink_reply_capacity];

_Static_assert(netlink_reply_capacity >= sizeof(astia_nlmsghdr) + sizeof(astia_nl_address),
               "netlink reply buffer must hold a full address row");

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

static void copy_name(char* destination, const char* source) {
    unsigned long index = 0;

    while (index < ASTIA_NL_IFNAME_MAX - 1 && source[index] != '\0') {
        destination[index] = source[index];
        ++index;
    }

    destination[index] = '\0';
}

static int netlink_open(void) {
    astia_sqe* sqe = claim(OP_SOCKET);

    if (sqe == 0)
        return -10;

    sqe->fd       = AF_NETLINK;
    sqe->op_flags = SOCK_DGRAM;

    const long fd = complete();

    return fd < 0 ? -11 : (int) fd;
}

static long netlink_send(int fd, const void* message, unsigned long length) {
    astia_sockaddr destination = {0};

    destination.family = AF_NETLINK;

    astia_sqe* sqe = claim(OP_SENDTO);

    if (sqe == 0)
        return -12;

    sqe->fd      = fd;
    sqe->offset  = (uint64_t) (uintptr_t) &destination;
    sqe->address = (uint64_t) (uintptr_t) message;
    sqe->length  = (uint32_t) length;

    return complete();
}

static long netlink_receive(int fd, void* buffer, unsigned long capacity) {
    astia_sockaddr source = {0};

    astia_sqe* sqe = claim(OP_RECVFROM);

    if (sqe == 0)
        return -14;

    sqe->fd      = fd;
    sqe->offset  = (uint64_t) (uintptr_t) &source;
    sqe->address = (uint64_t) (uintptr_t) buffer;
    sqe->length  = (uint32_t) capacity;

    return complete();
}

/* One request, one reply: a mutation answers with ASTIA_NLMSG_ERROR whose
 * error field is 0 when the change was applied, or a negative errno. */
static long netlink_request(int fd, unsigned short type, const void* body,
                            unsigned long length, unsigned seq) {
    static unsigned char request[sizeof(astia_nlmsghdr) + sizeof(astia_nl_address)];

    /* The only body this probe sends is an address row; refuse anything that
     * would not fit instead of overflowing the static request buffer. */
    if (length > sizeof request - sizeof(astia_nlmsghdr))
        return -20;

    astia_nlmsghdr* header = (astia_nlmsghdr*) request;

    header->length = (uint32_t) (sizeof *header + length);
    header->type   = type;
    header->flags  = 0;
    header->seq    = seq;
    header->pid    = 0;

    const unsigned char* input  = body;
    unsigned char*       output = request + sizeof *header;

    for (unsigned long index = 0; index < length; ++index)
        output[index] = input[index];

    if (netlink_send(fd, request, header->length) < 0)
        return -13;

    for (;;) {
        const long received = netlink_receive(fd, netlink_reply, sizeof netlink_reply);

        if (received < (long) sizeof(astia_nlmsghdr))
            return -15;

        const astia_nlmsghdr* answer = (const astia_nlmsghdr*) netlink_reply;

        /* Never trust the header's own length past what was received, and
         * only rows of the reply to our request. */
        if (answer->length < sizeof *answer ||
            answer->length > (unsigned long) received || answer->seq != seq)
            return -17;

        if (answer->type == ASTIA_NLMSG_ERROR) {
            if (answer->length < sizeof *answer + sizeof(astia_nlmsgerr))
                return -18;

            const astia_nlmsgerr* error =
                (const astia_nlmsgerr*) (netlink_reply + sizeof *answer);

            return error->error;
        }

        if (answer->type == ASTIA_NLMSG_DONE)
            return -19;
    }
}

/* Dump links over the netlink control socket, the interface netctl will use.
 * Returns 0 with *flags holding eth0's ASTIA_NL_LINK_* flags, -1 when eth0 is
 * not in the dump, or a negative stage code when the control path failed. */
static int query_eth0(int fd, unsigned* flags) {
    astia_nlmsghdr request = {0};

    request.length = sizeof request;
    request.type   = ASTIA_NL_GETLINK;
    request.seq    = 1;

    if (netlink_send(fd, &request, sizeof request) < 0)
        return -13;

    int present = 0;

    *flags = 0;

    for (;;) {
        const long received = netlink_receive(fd, netlink_reply, sizeof netlink_reply);

        if (received < (long) sizeof(astia_nlmsghdr))
            return -15;

        const astia_nlmsghdr* header = (const astia_nlmsghdr*) netlink_reply;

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
                (const astia_nl_link*) (netlink_reply + sizeof *header);

            if (same_name(row->name, "eth0")) {
                present = 1;
                *flags  = row->flags;
            }
        }
    }

    return present ? 0 : -1;
}

/* Read eth0's address row back from the GETADDR dump: the assignment and the
 * gateway a SETADDR/SETGATEWAY pair installed must be what the control plane
 * reports, not just what the requests returned. */
static int query_eth0_address(int fd, astia_nl_address* found) {
    astia_nlmsghdr request = {0};

    request.length = sizeof request;
    request.type   = ASTIA_NL_GETADDR;
    request.seq    = 4;

    if (netlink_send(fd, &request, sizeof request) < 0)
        return -13;

    int present = 0;

    for (;;) {
        const long received = netlink_receive(fd, netlink_reply, sizeof netlink_reply);

        if (received < (long) sizeof(astia_nlmsghdr))
            return -15;

        const astia_nlmsghdr* header = (const astia_nlmsghdr*) netlink_reply;

        if (header->length < sizeof *header ||
            header->length > (unsigned long) received || header->seq != request.seq)
            return -17;

        if (header->type == ASTIA_NLMSG_DONE)
            break;

        if (header->type == ASTIA_NLMSG_ERROR)
            return -16;

        if (header->type == ASTIA_NL_GETADDR &&
            header->length >= sizeof *header + sizeof(astia_nl_address)) {
            const astia_nl_address* row =
                (const astia_nl_address*) (netlink_reply + sizeof *header);

            if (same_name(row->name, "eth0")) {
                present = 1;
                *found  = *row;
            }
        }
    }

    return present ? 0 : -1;
}

/* TCP: one listener, one accepted connection, a line in and a marker out. */
static long tcp_socket(void) {
    astia_sqe* sqe = claim(OP_SOCKET);

    if (sqe == 0)
        return -30;

    sqe->fd       = AF_INET;
    sqe->op_flags = SOCK_STREAM;

    return complete();
}

static long tcp_bind(int fd, unsigned short port) {
    astia_sockaddr local = {0};

    local.len     = 8;
    local.family  = AF_INET;
    local.data[0] = (unsigned char) (port >> 8);
    local.data[1] = (unsigned char) (port & 0xff);
    /* data[2..5] stay zero: listen on every local address. */

    astia_sqe* sqe = claim(OP_BIND);

    if (sqe == 0)
        return -31;

    sqe->fd      = fd;
    sqe->address = (uint64_t) (uintptr_t) &local;

    return complete();
}

static long tcp_listen(int fd, unsigned backlog) {
    astia_sqe* sqe = claim(OP_LISTEN);

    if (sqe == 0)
        return -32;

    sqe->fd  = fd;
    sqe->aux = backlog;

    return complete();
}

static long tcp_accept(int fd, astia_sockaddr* peer) {
    astia_sqe* sqe = claim(OP_ACCEPT);

    if (sqe == 0)
        return -33;

    sqe->fd      = fd;
    sqe->address = (uint64_t) (uintptr_t) peer;

    return complete();
}

/* Receive until the newline that ends the host's line, or the buffer fills. */
static long tcp_receive_line(int fd, char* buffer, unsigned long capacity) {
    unsigned long used = 0;

    while (used + 1 < capacity) {
        astia_sqe* sqe = claim(OP_RECV);

        if (sqe == 0)
            return -34;

        sqe->fd      = fd;
        sqe->address = (uint64_t) (uintptr_t) (buffer + used);
        sqe->length  = (uint32_t) (capacity - 1 - used);

        const long received = complete();

        if (received <= 0)
            return received < 0 ? received : -35;

        used += (unsigned long) received;

        if (buffer[used - 1] == '\n')
            break;
    }

    buffer[used] = '\0';

    return (long) used;
}

static long tcp_send_all(int fd, const char* data, unsigned long length) {
    unsigned long sent = 0;

    while (sent < length) {
        astia_sqe* sqe = claim(OP_SEND);

        if (sqe == 0)
            return -36;

        sqe->fd      = fd;
        sqe->address = (uint64_t) (uintptr_t) (data + sent);
        sqe->length  = (uint32_t) (length - sent);

        const long written = complete();

        if (written <= 0)
            return written < 0 ? written : -37;

        sent += (unsigned long) written;
    }

    return (long) sent;
}

void init_main(unsigned long* stack) {
    (void) stack;

    static const char running[]   = "ppc net probe: init running\n";
    static const char missing[]   = "ppc net probe: eth0 missing\n";
    static const char down[]      = "ppc net probe: eth0 down\n";
    static const char up[]        = "ppc net probe: eth0 up\n";
    static const char addr_fail[] = "ppc net probe: address configuration failed\n";
    static const char addr_ok[]   = "ppc net probe: addr 10.0.2.15/24 gw 10.0.2.2\n";
    static const char send_fail[] = "ppc net probe: udp send failed\n";
    static const char sent[]      = "ppc net probe: udp sent\n";

    if (astia_io_setup(16, 0, &ring) < 0)
        astia_exit(1);

    (void) say(running, sizeof running - 1);

    const int fd = netlink_open();

    if (fd < 0) {
        (void) say(missing, sizeof missing - 1);
        astia_exit(2);
    }

    unsigned flags = 0;

    if (query_eth0(fd, &flags) != 0) {
        (void) say(missing, sizeof missing - 1);
        astia_exit(2);
    }

    if ((flags & (ASTIA_NL_LINK_UP | ASTIA_NL_LINK_ADMIN_UP)) !=
        (ASTIA_NL_LINK_UP | ASTIA_NL_LINK_ADMIN_UP)) {
        (void) say(down, sizeof down - 1);
        astia_exit(3);
    }

    (void) say(up, sizeof up - 1);

    /* eth0: 10.0.2.15/24, the QEMU user-net guest address, with 10.0.2.2 as
     * the gateway (the user-net host side). */
    astia_nl_address address = {0};

    address.family  = AF_INET;
    address.prefix  = 24;
    address.length  = 4;
    address.bytes[0] = 10;
    address.bytes[1] = 0;
    address.bytes[2] = 2;
    address.bytes[3] = 15;
    copy_name(address.name, "eth0");

    if (netlink_request(fd, ASTIA_NL_SETADDR, &address, sizeof address, 2) != 0) {
        (void) say(addr_fail, sizeof addr_fail - 1);
        astia_exit(4);
    }

    address.bytes[3] = 2;

    if (netlink_request(fd, ASTIA_NL_SETGATEWAY, &address, sizeof address, 3) != 0) {
        (void) say(addr_fail, sizeof addr_fail - 1);
        astia_exit(4);
    }

    astia_nl_address configured = {0};

    if (query_eth0_address(fd, &configured) != 0 || configured.prefix != 24 ||
        configured.length != 4 || configured.bytes[0] != 10 ||
        configured.bytes[1] != 0 || configured.bytes[2] != 2 ||
        configured.bytes[3] != 15 || configured.gateway_length != 4 ||
        configured.gateway[0] != 10 || configured.gateway[1] != 0 ||
        configured.gateway[2] != 2 || configured.gateway[3] != 2) {
        (void) say(addr_fail, sizeof addr_fail - 1);
        astia_exit(5);
    }

    (void) say(addr_ok, sizeof addr_ok - 1);

    astia_sqe* sqe = claim(OP_CLOSE);

    if (sqe != 0) {
        sqe->fd = fd;
        (void) complete();
    }

    /* One UDP datagram to the user-net host's discard port.  Port 9 is
     * benign: user-net routes it like any other on-link destination. */
    sqe = claim(OP_SOCKET);

    if (sqe == 0) {
        (void) say(send_fail, sizeof send_fail - 1);
        astia_exit(6);
    }

    sqe->fd       = AF_INET;
    sqe->op_flags = SOCK_DGRAM;

    const long udp = complete();

    if (udp < 0) {
        (void) say(send_fail, sizeof send_fail - 1);
        astia_exit(6);
    }

    astia_sockaddr destination = {0};

    destination.len    = 8;
    destination.family = AF_INET;
    destination.data[0] = 0;
    destination.data[1] = 9;
    destination.data[2] = 10;
    destination.data[3] = 0;
    destination.data[4] = 2;
    destination.data[5] = 2;

    static const char payload[] = "astia ppc32 net probe\n";

    sqe = claim(OP_SENDTO);

    if (sqe == 0) {
        (void) say(send_fail, sizeof send_fail - 1);
        astia_exit(7);
    }

    sqe->fd      = (int32_t) udp;
    sqe->offset  = (uint64_t) (uintptr_t) &destination;
    sqe->address = (uint64_t) (uintptr_t) payload;
    sqe->length  = sizeof payload - 1;

    const long written = complete();

    if (written != (long) (sizeof payload - 1)) {
        (void) say(send_fail, sizeof send_fail - 1);
        astia_exit(7);
    }

    (void) say(sent, sizeof sent - 1);

    /* The SSH topology without sshd: listen on 22, accept the host's
     * forwarded connection, read one line, answer with a marker. */
    static const char tcp_fail[]  = "ppc net probe: tcp failed\n";
    static const char listening[] = "ppc net probe: tcp listening 0.0.0.0:22\n";
    static const char accepted[]  = "ppc net probe: tcp accepted\n";
    static const char recv_tag[]  = "ppc net probe: tcp recv ";
    static const char reply[]     = "astia-ppc32-tcp-ok\n";
    static const char replied[]   = "ppc net probe: tcp reply sent\n";

    const long listener = tcp_socket();

    if (listener < 0 || tcp_bind((int) listener, 22) != 0 ||
        tcp_listen((int) listener, 4) != 0) {
        (void) say(tcp_fail, sizeof tcp_fail - 1);
        astia_exit(8);
    }

    (void) say(listening, sizeof listening - 1);

    astia_sockaddr peer = {0};
    const long     connection = tcp_accept((int) listener, &peer);

    if (connection < 0) {
        (void) say(tcp_fail, sizeof tcp_fail - 1);
        astia_exit(9);
    }

    (void) say(accepted, sizeof accepted - 1);

    static char line[128];

    const long received = tcp_receive_line((int) connection, line, sizeof line);

    if (received <= 0) {
        (void) say(tcp_fail, sizeof tcp_fail - 1);
        astia_exit(10);
    }

    unsigned long text = (unsigned long) received;

    if (line[text - 1] == '\n')
        --text;

    (void) say(recv_tag, sizeof recv_tag - 1);
    (void) say(line, text);
    (void) say("\n", 1);

    if (tcp_send_all((int) connection, reply, sizeof reply - 1) !=
        (long) (sizeof reply - 1)) {
        (void) say(tcp_fail, sizeof tcp_fail - 1);
        astia_exit(11);
    }

    (void) say(replied, sizeof replied - 1);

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
for index in "${!MODULE_DIRS[@]}"; do
    name="${MODULE_DIRS[$index]}"
    cp "${module_files[$index]}" "${work}/root/mod/${name}.km"
done

(
    cd "${work}/root"
    printf "%s\\n" sbin sbin/init mod mod/eth.km mod/ip.km mod/udp.km mod/tcp.km \
        mod/rtl8139.km dev tmp | cpio -o --format=newc --quiet >"${work}/initrd.cpio"
)

serial="${work}/serial.log"
: >"${serial}"

# Exactly the VM device line from /vid/vm/astia.ppc32/run, minus stdio serial.
# Serial goes to stdout so the log is readable while the guest is still
# running: the script waits for the guest's listener, drives the host side of
# the TCP exchange through QEMU's hostfwd, and only then stops the VM.
set +e
timeout --foreground -k 5 "${TIMEOUT}" "${QEMU}" \
    -machine ppce500 -m 128M \
    -device rtl8139,netdev=net0 \
    -netdev user,id=net0,hostfwd=tcp::2206-:22 \
    -nic none \
    -display none -monitor none -no-reboot \
    -serial stdio \
    -kernel "${KERNEL}" \
    -initrd "${work}/initrd.cpio" \
    </dev/null >"${serial}" 2>"${work}/qemu.err" &
qemu_pid=$!
set -e

listening=0
for ((tick = 0; tick < TIMEOUT * 10; ++tick)); do
    if grep -Fq 'ppc net probe: tcp listening' "${serial}"; then
        listening=1
        break
    fi
    kill -0 "${qemu_pid}" 2>/dev/null || break
    sleep 0.1
done

host_status=0
host_reply=
if [[ "${listening}" -ne 1 ]]; then
    echo "probe: FAIL - guest never reported a TCP listener" >&2
    host_status=1
# QEMU's hostfwd owns 127.0.0.1:2206; /dev/tcp is the bash client.
elif ! exec 3<>/dev/tcp/127.0.0.1/2206; then
    echo "probe: FAIL - host could not connect to 127.0.0.1:2206" >&2
    host_status=1
else
    printf 'hello from host\n' >&3
    if ! IFS= read -r -t 10 host_reply <&3; then
        echo "probe: FAIL - host read no reply from the guest" >&2
        host_status=1
    fi
    exec 3<&- 3>&-
fi

# The host can read the reply before the guest has finished logging that it
# sent it; give the serial marker a bounded moment to land before stopping
# the VM.
if [[ "${host_status}" -eq 0 ]]; then
    for ((tick = 0; tick < 50; ++tick)); do
        grep -Fq 'ppc net probe: tcp reply sent' "${serial}" && break
        sleep 0.1
    done
fi

kill "${qemu_pid}" 2>/dev/null || true
set +e
wait "${qemu_pid}" 2>/dev/null
status=$?
set -e

echo "qemu exit status: ${status} (143 is the probe's stop, 124 the timeout kill)"
echo "serial log: ${serial}"

if [[ "${host_status}" -eq 0 ]]; then
    if [[ "${host_reply}" == 'astia-ppc32-tcp-ok' ]]; then
        echo "host: connected 127.0.0.1:2206, sent 'hello from host', received '${host_reply}'"
    else
        echo "probe: FAIL - host reply '${host_reply}' is not 'astia-ppc32-tcp-ok'" >&2
        host_status=1
    fi
fi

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
    'ppc net probe: eth0 up' \
    'ppc net probe: addr 10.0.2.15/24 gw 10.0.2.2' \
    'ppc net probe: udp sent' \
    'ppc net probe: tcp listening 0.0.0.0:22' \
    'ppc net probe: tcp accepted' \
    'ppc net probe: tcp recv hello from host' \
    'ppc net probe: tcp reply sent' \
    'rtl8139::irq: rx packet' \
    'rtl8139::irq: tx completion'; do
    if ! grep -Fq "${expected}" "${serial}"; then
        echo "probe: FAIL - serial log lacks '${expected}'" >&2
        missing=1
    fi
done
if [ "${missing}" -ne 0 ]; then
    echo "probe: FAIL - eth0 did not come up or did not move a packet (see above)" >&2
    exit 1
fi
if [[ "${host_status}" -ne 0 ]]; then
    echo "probe: FAIL - host-side TCP exchange did not complete (see above)" >&2
    exit 1
fi
echo "probe: eth0 up via netlink, address/gateway set, UDP datagram sent"
echo "probe: rtl8139 asserted INTx (rx packet and tx completion reached the driver)"
echo "probe: TCP handshake and bidirectional data over rtl8139 (host <-> guest)"
echo "== errors =="
grep -iE 'error|failed|panic|fault|rejected' "${serial}" || echo "(no error lines)"
echo "== tail =="
tail -40 "${serial}"
