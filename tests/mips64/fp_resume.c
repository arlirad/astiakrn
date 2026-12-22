/*
 * Freestanding MIPS64 /sbin/init: FP register file, FCSR and $gp across a
 * parked kernel operation.
 *
 * A sleep on the AIO ring parks the calling thread inside the kernel until
 * the timer completes it; the completion is resumed from the scheduler, not
 * from the thread that parked.  The test loads sentinels, parks (a futex
 * wait with a timeout lets the idle context run and service the timer), and
 * checks them on return.  It exits 0 on success and prints markers on the
 * console.
 *
 * Build and boot it with the Malta VM:
 *   ASTIA_INIT_SOURCE=tests/mips64/fp_resume.c \
 *       scripts/make-mips64-initrd.sh /tmp/fp_resume.cpio
 *   qemu-system-mips64 -M malta -cpu Loongson-3A4000 -m 256M \
 *       -display none -monitor none -serial null -serial null -serial stdio \
 *       -no-reboot -nic none -initrd /tmp/fp_resume.cpio \
 *       -kernel <build>/src/astiakrn
 */
#include <astia/api/aio.h>
#include <astia/api/syscalls.h>

static astia_rings* ring;

static volatile uint32_t gate;

static unsigned long text_length(const char* text) {
    unsigned long length = 0;

    while (text[length] != '\0') {
        ++length;
    }

    return length;
}

/* Fill and publish one SQE, then kick the ring. */
static long submit_op(uint32_t op, int32_t fd, const void* buffer, uint64_t length,
                      uint64_t offset, uint64_t user_data) {
    astia_sqe* sqe = astia_sqe_slot(ring);
    if (sqe == 0)
        return -1;

    *sqe = (astia_sqe){0};

    sqe->op        = op;
    sqe->fd        = fd;
    sqe->address   = (uint64_t) (uintptr_t) buffer;
    sqe->length    = length;
    sqe->offset    = offset;
    sqe->user_data = user_data;

    astia_sq_publish(ring, 1);

    return astia_io_submit(ring, 1);
}

/* Wait for the next completion, with a wall-clock bound so a lost wakeup
   fails the boot instead of hanging it. */
static long reap_op(void) {
    astia_timespec start;
    astia_timespec now;

    (void) astia_clock_gettime(CLOCK_MONOTONIC, &start);

    for (;;) {
        if (astia_cq_ready(ring) != 0) {
            astia_cqe* cqe = astia_cq_peek(ring);

            const long result = cqe != 0 ? cqe->result : -1;

            astia_cq_consume(ring, 1);

            return result;
        }

        (void) astia_yield();
        (void) astia_clock_gettime(CLOCK_MONOTONIC, &now);

        if (now.tv_sec - start.tv_sec >= 2)
            return -2;
    }
}

static long ring_op(uint32_t op, int32_t fd, const void* buffer, uint64_t length,
                    uint64_t offset, uint64_t user_data) {
    if (submit_op(op, fd, buffer, length, offset, user_data) < 0)
        return -1;

    return reap_op();
}

static void say(const char* text) {
    (void) ring_op(OP_WRITE, 1, text, text_length(text), 0, 0x7a11);
}

static void hex(const char* tag, uint64_t value) {
    char out[48];
    int  at = 0;

    while (tag[at] != '\0') {
        out[at] = tag[at];

        ++at;
    }

    out[at++] = '0';
    out[at++] = 'x';

    for (int shift = 60; shift >= 0; shift -= 4) {
        const unsigned digit = (unsigned) ((value >> shift) & 0xf);

        out[at++] = (char) (digit < 10 ? '0' + digit : 'a' + digit - 10);
    }

    out[at++] = '\n';
    out[at]   = '\0';

    say(out);
}

void _start(void) {
    if (astia_io_setup(8, 0, &ring) != 0 || ring == 0)
        astia_exit(11);

    say("FPRESUME:start\n");

    const uint64_t fp_sentinel = 0x4045000000000000ull; /* 42.0 */
    const uint64_t gp_sentinel = 0xdead000012345678ull;

    uint64_t gp_at_park = 0;

    /* This image is built -mno-gpopt and never uses $gp, so a sentinel is
       safe and any change across the park is the kernel's doing. */
    __asm__ volatile("move $28, %0" : : "r"(gp_sentinel));
    __asm__ volatile("move $s5, $28");
    __asm__ volatile("move %0, $28" : "=r"(gp_at_park));
    __asm__ volatile(".set push\n\t.set hardfloat\n\t.set fp=64\n\t"
                     "dmtc1 %0, $f20\n\t"
                     ".set pop"
                     :
                     : "r"(fp_sentinel));
    __asm__ volatile(".set push\n\t.set hardfloat\n\t"
                     "ctc1 %0, $31\n\t"
                     ".set pop"
                     :
                     : "r"((uint32_t) (1u << 24))); /* rounding mode RZ */

    say("FPRESUME:parking\n");

    if (submit_op(OP_SLEEP, -1, 0, 0, 20ull * 1000ull * 1000ull, 0x51ee) < 0)
        astia_exit(12);

    /* The idle context services the timer while this thread is parked on
       the futex; the sleep completion is then already in the CQ.  The futex
       deadline is absolute CLOCK_MONOTONIC. */
    astia_timespec timeout;

    (void) astia_clock_gettime(CLOCK_MONOTONIC, &timeout);

    timeout.tv_nsec += 200000000;

    if (timeout.tv_nsec >= 1000000000) {
        timeout.tv_nsec -= 1000000000;
        timeout.tv_sec += 1;
    }

    (void) astia_futex((uint64_t*) &gate, FUTEX_WAIT_PRIVATE, 0, &timeout, 0, 0);

    const long slept = reap_op();

    uint64_t fp_after   = 0;
    uint32_t fcsr_after = 0;
    uint64_t gp_after   = 0;
    uint64_t s5_after   = 0;

    __asm__ volatile(".set push\n\t.set hardfloat\n\t.set fp=64\n\t"
                     "dmfc1 %0, $f20\n\t"
                     ".set pop"
                     : "=r"(fp_after));
    __asm__ volatile(".set push\n\t.set hardfloat\n\t"
                     "cfc1 %0, $31\n\t"
                     ".set pop"
                     : "=r"(fcsr_after));
    __asm__ volatile("move %0, $28" : "=r"(gp_after));
    __asm__ volatile("move %0, $s5" : "=r"(s5_after));

    hex("FPRESUME:gp-before", gp_at_park);
    hex("FPRESUME:gp-after ", gp_after);
    hex("FPRESUME:s5-after ", s5_after);
    hex("FPRESUME:fp-after ", fp_after);
    hex("FPRESUME:fcsr     ", fcsr_after);
    hex("FPRESUME:slept    ", (uint64_t) slept);

    if (fp_after != fp_sentinel) {
        say("FPRESUME:fp-clobbered\n");
        astia_exit(16);
    }

    if (gp_after != gp_at_park || s5_after != gp_at_park) {
        say("FPRESUME:gp-clobbered\n");
        astia_exit(17);
    }

    if (((fcsr_after >> 24) & 0x3u) != 1u) {
        say("FPRESUME:fcsr-clobbered\n");
        astia_exit(18);
    }

    say("FPRESUME:ok\n");
    astia_exit(0);
}
