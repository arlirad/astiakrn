/*
 * First userspace image: the userspace ABI in one program.
 *
 * It crosses ring 3 through <astia/api/syscalls.h> (direct calls) and
 * <astia/api/aio.h> (the async rings), and reports the step it reached
 * as its exit status — 0 means every check passed. The boot test greps
 * for the kernel's "user thread exit status=0" line, so a failure at any
 * numbered step fails the test with the number in the serial log:
 *
 *   1  getpid
 *   2-5   clock_gettime: read, range, wall-clock origin, no regression
 *   30    times(): elapsed and CPU ticks grow under a busy loop
 *   6-7   io_setup + the ring's magic read *from ring 3* — proof that
 *         the ring is mapped user-accessible rather than kernel-only
 *   8-10  OPENAT /sbin/init through the ring
 *   11-12 STATX in fstat form (address NULL) on that descriptor
 *   13-14 STATX in path form, same size as the fstat reading
 *   15    CLOSE
 *   16-17 io_submit with no SQEs returns without waiting for a completion
 *   18    io_destroy
 *   19    the startup frame proc::spawnve built on the entry stack:
 *         argc/argv/envp exactly as the kernel was handed them
 *         (checked first, numbered last)
 *   20    user-pointer validation: kernel-half and unmapped addresses
 *         must come back -EFAULT, never be touched
 *   21    spawnve: bad path/vector/element pointers come back
 *         -ENOENT/-ENOEXEC/-EFAULT without a trace, and the fixture's own
 *         process (every boot's first spawn, pid 1) spawns and reaps
 *         one full copy of itself — children skip that case or they
 *         would recurse forever.  Each check exits with its own code:
 *         121 missing image, 122 malformed image, 123 bad path pointer,
 *         124 bad argv pointer, 125 unmapped argv pointer, 126 bad argv
 *         element, 127 unterminated vector, 128 self-spawn failed,
 *         129 self-spawn did not exit 0
 *   22    READV over four iovecs, one of them empty, checked against a
 *         plain READ of the same range: a walk that stopped on the empty
 *         entry, or that restarted per entry, shows up as content in the
 *         wrong place rather than as a wrong count
 *   23    the same list past the kernel's entry cap comes back -EINVAL
 *         whole, never as a silently truncated read
 *   24    WRITEV the same way, then read the file back and compare the
 *         bytes: the direction that fills pages is checked by content,
 *         not only by count
 *   27    a read into a read-only mapping is -EFAULT and writes nothing
 *   28    the same read into a writable mapping still fills it
 *   29    a half-writable READ range is refused whole: -EFAULT, and the
 *         writable half keeps its bytes
 */

#include <astia/api/aio.h>
#include <astia/api/syscalls.h>

void* memset(void* destination, int value, unsigned long length) {
    unsigned char* bytes = destination;

    for (unsigned long i = 0; i < length; ++i) {
        bytes[i] = (unsigned char) value;
    }

    return destination;
}

void* memcpy(void* destination, const void* source, unsigned long length) {
    unsigned char*       output = destination;
    const unsigned char* input  = source;

    for (unsigned long i = 0; i < length; ++i) {
        output[i] = input[i];
    }

    return destination;
}

static astia_sqe* fill(astia_rings* ring, uint32_t op, int32_t fd, uint64_t address,
                       uint64_t offset, uint32_t length, uint64_t tag) {
    astia_sqe* s = astia_sqe_slot(ring);
    if (s == NULL)
        return NULL;

    *s           = (astia_sqe){0};
    s->op        = op;
    s->fd        = fd;
    s->address   = address;
    s->offset    = offset;
    s->length    = length;
    s->user_data = tag;

    return s;
}

/* Publish the filled slot, kick it, and return the completion's result. */
static long kick(astia_rings* ring, uint64_t tag, long* rc_out) {
    astia_cqe* c;

    astia_sq_publish(ring, 1);

    *rc_out = astia_io_submit(ring, 1);

    if (*rc_out < 0)
        return *rc_out;

    c = astia_cq_peek(ring);

    if (c == NULL || c->user_data != tag) {
        *rc_out = -1; /* kick ran but no completion for us */

        return -1;
    }

    astia_cq_consume(ring, 1); /* reap it: advance head past this one */

    *rc_out = 0;

    return c->result;
}

static long kick_sleep(astia_rings* ring, uint64_t tag, long* rc_out) {
    astia_cqe* c;
    /* astia_sigwait() takes the split set: the classic mask carries
       ASTIA_SIGAIO, the realtime half stays empty. */
    astia_sigset_t signal_set = {};
    int32_t        signal;

    signal_set.mask = (uint32_t) 1u << ASTIA_SIGAIO;

    astia_sq_publish(ring, 1);

    *rc_out = astia_io_submit(ring, 1);

    if (*rc_out < 0)
        return *rc_out;

    for (;;) {
        c = astia_cq_peek(ring);

        if (c != NULL && c->user_data == tag) {
            long result = c->result;

            astia_cq_consume(ring, 1);

            *rc_out = 0;

            return result;
        }

        if (astia_sigwait(&signal_set, &signal) < 0 || signal != ASTIA_SIGAIO)
            break;
    }

    *rc_out = -1;

    return -1;
}

static int streq(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }

    return *a == *b;
}

static int prefix(const char* text, const char* stem) {
    while (*stem != '\0' && *text == *stem) {
        ++text;
        ++stem;
    }

    return *stem == '\0';
}

void c_main(const long* frame) {
    const long argc = frame[0];

    const char** argv = (const char**) &frame[1];
    const char** envp = &argv[argc + 1];

    /* --- the startup frame the kernel built ------------------------- */
    if (argc != 2 || argv[0] == NULL || argv[1] == NULL || argv[2] != NULL)
        astia_exit(19);

    if (!streq(argv[0], "/sbin/init") || !streq(argv[1], "--flag"))
        astia_exit(19);

    if (envp[0] == NULL || envp[1] != NULL || !prefix(envp[0], "HOME="))
        astia_exit(19);

    astia_rings*   ring = NULL;
    astia_stat     st;
    astia_stat     st_path;
    astia_timespec first;
    astia_timespec second;
    astia_timespec wall;
    astia_timespec budget;
    astia_timespec slept;

    long rc;
    long fd;

    uint64_t tag = 1;

    if (astia_getpid() < 0)
        astia_exit(1);

    if (astia_getpid() == 1) {
        if (astia_getppid() != 0)
            astia_exit(1);
    }

    /* --- direct calls: the clock ------------------------------------ */
    if (astia_clock_gettime(CLOCK_MONOTONIC, &first) != 0)
        astia_exit(2);

    if (first.tv_nsec < 0 || first.tv_nsec >= 1000000000LL)
        astia_exit(3);

    if (astia_clock_gettime(CLOCK_REALTIME, &wall) != 0 || wall.tv_sec < 1000000000LL)
        astia_exit(4);

    if (astia_clock_gettime(CLOCK_MONOTONIC, &second) != 0)
        astia_exit(5);

    if (second.tv_sec < first.tv_sec ||
        (second.tv_sec == first.tv_sec && second.tv_nsec < first.tv_nsec))
        astia_exit(5);

    /* --- times(): elapsed and CPU ticks ----------------------------- */
    {
        astia_tms before;
        astia_tms after;

        volatile unsigned long sink = 0;

        if (astia_times(&before) != 0 || before.tick_hz != 100 ||
            before.cutime_ticks != 0 || before.cstime_ticks != 0)
            astia_exit(30);

        do {
            for (unsigned long i = 0; i < 10000; ++i) {
                sink += i;
            }

            if (astia_times(&after) != 0)
                astia_exit(30);
        } while (after.elapsed_ticks < before.elapsed_ticks + 5);

        if (after.elapsed_ticks < before.elapsed_ticks ||
            after.utime_ticks < before.utime_ticks ||
            after.stime_ticks < before.stime_ticks ||
            after.utime_ticks + after.stime_ticks <=
                before.utime_ticks + before.stime_ticks ||
            after.utime_ticks + after.stime_ticks > after.elapsed_ticks)
            astia_exit(30);
    }

    /* --- the ring must be *our* memory ------------------------------ */
    if (astia_io_setup(8, 0, &ring) != 0 || ring == NULL)
        astia_exit(6);

    if (ring->magic != RINGS_MAGIC)
        astia_exit(7);

    if (fill(ring, OP_SLEEP, -1, 0, 0, 0, tag) == NULL)
        astia_exit(8);

    if (kick(ring, tag++, &rc) != 0 || rc != 0)
        astia_exit(8);

    /* --- OP_SLEEP completes from the timer hook --------------------- */
    if (fill(ring, OP_SLEEP, -1, 0, 20000000, 0, tag) == NULL)
        astia_exit(8);

    if (kick_sleep(ring, tag++, &rc) != 0 || rc != 0)
        astia_exit(8);

    if (astia_clock_gettime(CLOCK_MONOTONIC, &slept) != 0 ||
        slept.tv_sec < second.tv_sec ||
        (slept.tv_sec == second.tv_sec && slept.tv_nsec <= second.tv_nsec))
        astia_exit(8);

    {
        const uint64_t deadline = (uint64_t) slept.tv_sec * 1000000000ull +
                                  (uint64_t) slept.tv_nsec + 20000000ull;
        astia_sqe* absolute = fill(ring, OP_SLEEP, -1, 0, deadline, 0, tag);
        if (absolute == NULL)
            astia_exit(8);

        absolute->op_flags = SLEEP_ABSOLUTE;

        if (kick_sleep(ring, tag++, &rc) != 0 || rc != 0)
            astia_exit(8);

        if (astia_clock_gettime(CLOCK_MONOTONIC, &slept) != 0 ||
            (uint64_t) slept.tv_sec * 1000000000ull + (uint64_t) slept.tv_nsec < deadline)
            astia_exit(8);
    }

    /* --- OPENAT /sbin/init ------------------------------------------ */
    if (fill(ring, OP_OPENAT, -1, (uint64_t) (uintptr_t) "/sbin/init", 0, 0, tag) == NULL)
        astia_exit(8);

    fd = kick(ring, (uint64_t) tag++, &rc);

    if (rc < 0)
        astia_exit(9);

    if (fd < 0)
        astia_exit(10);

    /* --- STATX, fstat form: address NULL, fd is the target ---------- */
    st.size = 0;

    if (fill(ring, OP_STATX, (int32_t) fd, 0, (uint64_t) (uintptr_t) &st,
             (uint32_t) sizeof st, tag) == NULL)
        astia_exit(11);

    rc = kick(ring, (uint64_t) tag++, &(long){0});

    if (rc != 0 || st.size == 0)
        astia_exit(12);

    /* --- STATX, path form: address is the pathname ------------------ */
    if (fill(ring, OP_STATX, -1, (uint64_t) (uintptr_t) "/sbin/init",
             (uint64_t) (uintptr_t) &st_path, (uint32_t) sizeof st_path, tag) == NULL)
        astia_exit(13);

    rc = kick(ring, (uint64_t) tag++, &(long){0});

    if (rc != 0 || st_path.size != st.size)
        astia_exit(14);

    /* --- READV: four iovecs, one of them empty, one operation ---------
       The kernel walks the list, so the bytes have to land in their own
       iovecs.  Comparing against a plain READ of the same range is what
       turns "the walk stopped early" or "the walk restarted on every
       entry" into content in the wrong place.  A zero-length entry is
       legal and must be dropped, not stopped on. */
    {
        char expect[64];
        char part0[8];
        char part1[32];
        char part2[24];

        astia_iovec iov[4];

        int i;

        if (fill(ring, OP_READ, (int32_t) fd, (uint64_t) (uintptr_t) expect, 0,
                 (uint32_t) sizeof expect, tag) == NULL)
            astia_exit(22);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != (long) sizeof expect)
            astia_exit(22);

        iov[0].base = part0;
        iov[0].len  = sizeof part0;
        iov[1].base = part1;
        iov[1].len  = 0;
        iov[2].base = part1;
        iov[2].len  = sizeof part1;
        iov[3].base = part2;
        iov[3].len  = sizeof part2;

        if (fill(ring, OP_READV, (int32_t) fd, (uint64_t) (uintptr_t) iov, 0, 4, tag) ==
            NULL)
            astia_exit(22);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != (long) sizeof expect)
            astia_exit(22);

        for (i = 0; i < (int) sizeof part0; ++i) {
            if (part0[i] != expect[i])
                astia_exit(22);
        }

        for (i = 0; i < (int) sizeof part1; ++i) {
            if (part1[i] != expect[sizeof part0 + i])
                astia_exit(22);
        }

        for (i = 0; i < (int) sizeof part2; ++i) {
            if (part2[i] != expect[sizeof part0 + sizeof part1 + i])
                astia_exit(22);
        }
    }

    /* --- a read fills its buffer, so the buffer must be writable -------
       A mapping that is readable but not writable is a legal source and
       not a legal destination.  The kernel must refuse the whole range
       with -EFAULT before the device writes anything: a partially
       writable range must not leave the writable head filled. */
    {
        const long read_only = astia_mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (read_only < 0)
            astia_exit(27);

        unsigned char* page = (unsigned char*) (uintptr_t) read_only;

        page[0] = 0xA5;
        page[1] = 0x5A;

        if (astia_mprotect(page, 4096, PROT_READ) != 0)
            astia_exit(27);

        if (fill(ring, OP_READ, (int32_t) fd, (uint64_t) (uintptr_t) page, 0, 16, tag) ==
            NULL)
            astia_exit(27);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != -EFAULT)
            astia_exit(27);

        if (astia_mprotect(page, 4096, PROT_READ | PROT_WRITE) != 0)
            astia_exit(27);

        if (page[0] != 0xA5 || page[1] != 0x5A)
            astia_exit(27);

        if (astia_munmap(page, 4096) != 0)
            astia_exit(27);
    }

    /* A writable mapping is still a legal read destination. */
    {
        const long writable = astia_mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (writable < 0)
            astia_exit(28);

        unsigned char* page = (unsigned char*) (uintptr_t) writable;

        memset(page, 0, 4096);

        if (fill(ring, OP_READ, (int32_t) fd, (uint64_t) (uintptr_t) page, 0, 4, tag) ==
            NULL)
            astia_exit(28);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != 4)
            astia_exit(28);

        if (page[0] != 0x7F || page[1] != 'E' || page[2] != 'L' || page[3] != 'F')
            astia_exit(28);

        if (astia_munmap(page, 4096) != 0)
            astia_exit(28);
    }

    /* Half writable, half read-only: refused whole, with the writable
       half left exactly as it was. */
    {
        const long mixed = astia_mmap(NULL, 2 * 4096, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mixed < 0)
            astia_exit(29);

        unsigned char* pages = (unsigned char*) (uintptr_t) mixed;

        pages[0]    = 0x11;
        pages[4096] = 0x22;

        if (astia_mprotect(pages + 4096, 4096, PROT_READ) != 0)
            astia_exit(29);

        if (fill(ring, OP_READ, (int32_t) fd, (uint64_t) (uintptr_t) pages, 0, 2 * 4096,
                 tag) == NULL)
            astia_exit(29);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != -EFAULT)
            astia_exit(29);

        if (astia_mprotect(pages + 4096, 4096, PROT_READ | PROT_WRITE) != 0)
            astia_exit(29);

        if (pages[0] != 0x11 || pages[4096] != 0x22)
            astia_exit(29);

        if (astia_munmap(pages, 2 * 4096) != 0)
            astia_exit(29);
    }

    /* --- past the entry cap the list is refused whole ----------------- */
    {
        astia_iovec many[ASTIA_IOV_MAX + 1];

        int i;

        for (i = 0; i <= ASTIA_IOV_MAX; ++i) {
            many[i].base = &many[i];
            many[i].len  = 1;
        }

        if (fill(ring, OP_READV, (int32_t) fd, (uint64_t) (uintptr_t) many, 0,
                 ASTIA_IOV_MAX + 1, tag) == NULL)
            astia_exit(23);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != -EINVAL)
            astia_exit(23);
    }

    /* --- WRITEV, then read it back: content, not just count ----------- */
    {
        char w0[5];
        char w1[7];
        char w2[11];
        char back[23];

        astia_iovec iov[3];
        astia_sqe*  osqe;
        int32_t     wfd;
        int32_t     rfd;

        int i;

        for (i = 0; i < (int) sizeof w0; ++i) {
            w0[i] = (char) ('a' + i);
        }

        for (i = 0; i < (int) sizeof w1; ++i) {
            w1[i] = (char) ('0' + i);
        }

        for (i = 0; i < (int) sizeof w2; ++i) {
            w2[i] = (char) ('A' + i);
        }

        osqe =
            fill(ring, OP_OPENAT, -1, (uint64_t) (uintptr_t) "/tmp/readv.bin", 0, 0, tag);
        if (osqe == NULL)
            astia_exit(24);

        osqe->op_flags = O_CREAT | O_RDWR | O_TRUNC;
        wfd            = (int32_t) kick(ring, (uint64_t) tag++, &(long){0});
        if (wfd < 0)
            astia_exit(24);

        iov[0].base = w0;
        iov[0].len  = sizeof w0;
        iov[1].base = w1;
        iov[1].len  = sizeof w1;
        iov[2].base = w2;
        iov[2].len  = sizeof w2;

        if (fill(ring, OP_WRITEV, wfd, (uint64_t) (uintptr_t) iov, 0, 3, tag) == NULL)
            astia_exit(24);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != (long) sizeof back)
            astia_exit(24);

        if (fill(ring, OP_CLOSE, wfd, 0, 0, 0, tag) == NULL)
            astia_exit(24);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != 0)
            astia_exit(24);

        if (fill(ring, OP_OPENAT, -1, (uint64_t) (uintptr_t) "/tmp/readv.bin", 0, 0,
                 tag) == NULL)
            astia_exit(24);

        rfd = (int32_t) kick(ring, (uint64_t) tag++, &(long){0});
        if (rfd < 0)
            astia_exit(24);

        if (fill(ring, OP_READ, rfd, (uint64_t) (uintptr_t) back, 0,
                 (uint32_t) sizeof back, tag) == NULL)
            astia_exit(24);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != (long) sizeof back)
            astia_exit(24);

        /* At the end of the file a read is a completed nothing — 0 bytes,
           not an operation the engine parks and waits on a resume for that
           will never come.  This is the one outcome the submit() protocol's
           return value cannot carry, so it is asserted here rather than
           left to whatever the next reader of this file happens to ask. */
        {
            char eof_byte = 'x';

            uint64_t at = (uint64_t) sizeof back;

            if (fill(ring, OP_READ, rfd, (uint64_t) (uintptr_t) &eof_byte, at, 1, tag) ==
                NULL)
                astia_exit(25);

            if (kick(ring, (uint64_t) tag++, &(long){0}) != 0)
                astia_exit(25);

            if (eof_byte != 'x')
                astia_exit(25);
        }

        if (fill(ring, OP_CLOSE, rfd, 0, 0, 0, tag) == NULL)
            astia_exit(24);

        if (kick(ring, (uint64_t) tag++, &(long){0}) != 0)
            astia_exit(24);

        for (i = 0; i < (int) sizeof w0; ++i) {
            if (back[i] != w0[i])
                astia_exit(24);
        }

        for (i = 0; i < (int) sizeof w1; ++i) {
            if (back[sizeof w0 + i] != w1[i])
                astia_exit(24);
        }

        for (i = 0; i < (int) sizeof w2; ++i) {
            if (back[sizeof w0 + sizeof w1 + i] != w2[i])
                astia_exit(24);
        }
    }

    /* --- CLOSE ------------------------------------------------------- */
    if (fill(ring, OP_CLOSE, (int32_t) fd, 0, 0, 0, tag) == NULL)
        astia_exit(15);

    rc = kick(ring, (uint64_t) tag++, &(long){0});
    if (rc != 0)
        astia_exit(15);

    /* --- submit does not wait for a completion ----------------------- */
    if (astia_cq_peek(ring) != NULL)
        astia_exit(16);

    if (astia_io_submit(ring, 0) != 0)
        astia_exit(17);

    if (astia_io_destroy(ring) != 0)
        astia_exit(18);

    /* --- user pointers are validated, not trusted ------------------- */
    /* A kernel-half address: the process map shares the kernel half, so
       without validation this would write the exit status into kernel
       memory.  An unmapped user page: rejected the same way. */
    if (astia_waitpid(-1, (int32_t*) 0xFFFFFFFF80000000ull) != -EFAULT)
        astia_exit(20);

    if (astia_clock_gettime(CLOCK_MONOTONIC, (astia_timespec*) 0x1234) != -EFAULT)
        astia_exit(20);

    /* --- spawnve: the three arguments are validated user pointers --- */
    if (astia_spawnve("/sbin/no-such-image", NULL, NULL) != -ENOENT)
        astia_exit(121); /* missing image */

    if (astia_spawnve("/sbin/truncated-elf", NULL, NULL) != -ENOEXEC)
        astia_exit(122); /* malformed image */

    /* Every malformed image is rejected with a clean error, never a panic,
       hang or fault: each spawn must fail and the process must continue. */
    if (astia_spawnve("/sbin/mal-bad-phoff", NULL, NULL) >= 0)
        astia_exit(130);

    if (astia_spawnve("/sbin/mal-bad-phnum", NULL, NULL) >= 0)
        astia_exit(131);

    if (astia_spawnve("/sbin/mal-filesz-gt-memsz", NULL, NULL) >= 0)
        astia_exit(132);

    if (astia_spawnve("/sbin/mal-segment-beyond", NULL, NULL) >= 0)
        astia_exit(133);

    if (astia_spawnve("/sbin/mal-bad-interp", NULL, NULL) >= 0)
        astia_exit(134);

    if (astia_spawnve("/sbin/mal-entry-outside", NULL, NULL) >= 0)
        astia_exit(135);

    if (astia_spawnve((const char*) 0xFFFFFFFF80000000ull, NULL, NULL) != -EFAULT)
        astia_exit(123); /* bad path pointer */

    if (astia_spawnve("/sbin/init", (char* const*) 0xFFFFFFFF80000000ull, NULL) !=
        -EFAULT)
        astia_exit(124); /* bad argv pointer */

    if (astia_spawnve("/sbin/init", (char* const*) 0x1234ull, NULL) != -EFAULT)
        astia_exit(125); /* unmapped argv pointer */

    {
        char* bad_element[] = {(char*) 0xFFFFFFFF80000000ull, NULL};

        if (astia_spawnve("/sbin/init", bad_element, NULL) != -EFAULT)
            astia_exit(126); /* bad argv element */
    }

    /* an unterminated vector is cut off with -E2BIG, never walked */
    {
        char* oversized[512];

        for (int i = 0; i < 512; ++i) {
            oversized[i] = (char*) "/sbin/init";
        }

        if (astia_spawnve("/sbin/init", oversized, NULL) != -E2BIG)
            astia_exit(127); /* unterminated vector */
    }

    /* One real child — but only from the fixture's own process: every
       boot's first spawn is pid 1, and the child re-runs every step
       including this one, so without the guard each child would spawn
       itself forever.  argv/envp are exactly what step 19 demands. */
    if (astia_getpid() == 1) {
        char* child_argv[] = {(char*) "/sbin/init", (char*) "--flag", NULL};
        char* child_envp[] = {(char*) "HOME=/", NULL};

        long child = astia_spawnve("/sbin/init", child_argv, child_envp);

        int32_t child_status = -1;

        if (child <= 0)
            astia_exit(128); /* self-spawn failed */

        if (astia_waitpid((int32_t) child, &child_status) != child || child_status != 0)
            astia_exit(129); /* self-spawn did not exit 0 */

        /* The first program linked against libc.so instead of the archive. */
        char* dyn_argv[] = {(char*) "/bin/dyn_libc", NULL};

        long dyn_child = astia_spawnve("/bin/dyn_libc", dyn_argv, NULL);

        int32_t dyn_status = -1;

        if (dyn_child <= 0)
            astia_exit(26); /* spawn itself failed */

        if (astia_waitpid((int32_t) dyn_child, &dyn_status) != dyn_child ||
            dyn_status != 0)
            astia_exit(25);
    }

    astia_exit(0);

    for (;;) {
        __asm__ volatile("hlt");
    }
}

/* The only arch-specific part: at entry %rsp points at argc, so hand
   the unmodified frame to C before any prologue moves the stack. */
__asm__(".globl _start\n"
        "_start:\n"
        "    movq %rsp, %rdi\n"
        "    call c_main\n"
        "    ud2\n");
