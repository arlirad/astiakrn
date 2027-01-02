#pragma once

/*
 * astia/api/syscalls.h — raw syscall layer of the userspace ABI.
 *
 * Contents: the architecture-independent SYS_* number table, the
 * astia_raw6() trap, typed inline wrappers for the direct calls, the flag
 * constants those calls consume, and astia_timespec.
 *
 * Direct calls return at once or run to completion inline:
 * mmap/mprotect, clock reads, exit, yield, id queries, spawnve (child
 * setup, never a wait) and astia_futex() (the one deliberate
 * synchronization primitive; its uncontended path never sleeps).
 * astia_waitpid is the one direct call that may sleep — halt-and-wake
 * until a child exits.  Everything that must wait on I/O — read, write,
 * open, close, stat, poll, sleep, networking — lives on the async rings
 * in <astia/api/aio.h>.  There are no synchronous read/write syscalls
 * anywhere in the ABI.
 *
 * Return convention: >= 0 on success, or a negative value from
 * <astia/api/errno.h>.  Public syscall numbers are architecture-independent.
 * The table is contiguous 0..98; uname lives at 70 and new public calls append
 * from 99.  The API_VERSION constant below versions the AIO ring layout, not
 * the syscall table.
 *
 * Naming: constants are unprefixed — the astia/api/ include path is the
 * namespace — while types and functions keep the astia_ prefix because
 * they live in the global namespace; utility macros keep ASTIA_ because
 * the preprocessor has no namespace.
 *
 * This layer is what a future libc's syscall shims sit on.
 */

#include <astia/api/errno.h>
#include <astia/api/signal.h>
#include <astia/api/signal_stack.h>

#include "wait.h"

#include <stdint.h>

#if defined(__x86_64__) || defined(__aarch64__) || defined(__sparc64__) || \
    defined(__powerpc64__) || (defined(__riscv) && __riscv_xlen == 64) ||  \
    (defined(__mips__) && defined(__mips64))
#if __SIZEOF_POINTER__ != 8
#error "Astia userspace ABI requires a 64-bit pointer width on this target"
#endif
#elif defined(__arm__) || defined(__i386__) || defined(__mips__) || \
    defined(__powerpc__) || defined(__riscv) || defined(__sparc__)
#if __SIZEOF_POINTER__ != 4
#error "Astia userspace ABI requires a 32-bit pointer width on this target"
#endif
#else
#error "Astia userspace ABI is unsupported on this target"
#endif

#if defined(__cplusplus)
#if __cplusplus < 201103L
#error "astia/api/syscalls.h requires C++11 or later"
#endif
#elif !defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L
#error "astia/api/syscalls.h requires C11 or later"
#endif

/* utility macros keep the ASTIA_ prefix: the preprocessor has no namespace */
#if defined(__cplusplus)
#define ASTIA_NORETURN [[noreturn]]
#define ASTIA_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define ASTIA_NORETURN _Noreturn
#define ASTIA_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* version of the AIO ring layout; not the syscall number table */
enum { API_VERSION = 1 };

/* ------------------------------------------------------------------ */
/* syscall numbers — architecture-independent, contiguous 0..98.      */
/* ------------------------------------------------------------------ */

enum {
    /* ring management; the typed wrappers live in <astia/api/aio.h> */
    SYS_IO_SETUP    = 0,
    SYS_IO_DESTROY  = 1,
    SYS_IO_SUBMIT   = 2,
    SYS_IO_REGISTER = 3,
    /* never-blocking direct calls */
    SYS_MMAP                  = 4,
    SYS_MUNMAP                = 5,
    SYS_MPROTECT              = 6,
    SYS_CLOCK_GETTIME         = 7,
    SYS_CLOCK_SETTIME         = 91,
    SYS_EXIT                  = 8,
    SYS_YIELD                 = 9,
    SYS_GETPID                = 10,
    SYS_GETTID                = 11,
    SYS_FUTEX                 = 12,
    SYS_WAITPID               = 13,
    SYS_SPAWNVE               = 14,
    SYS_FORK                  = 15,
    SYS_THREAD_CREATE         = 16,
    SYS_THREAD_EXIT           = 17,
    SYS_THREAD_JOIN           = 18,
    SYS_THREAD_DETACH         = 19,
    SYS_KILL                  = 20,
    SYS_SIGACTION             = 21,
    SYS_SIGPROCMASK           = 22,
    SYS_THREAD_CREATE2        = 23,
    SYS_EXECVE                = 24,
    SYS_SIGSUSPEND            = 25,
    SYS_GETPGRP               = 26,
    SYS_SETPGID               = 27,
    SYS_SETSID                = 28,
    SYS_SIGRETURN             = 29,
    SYS_CHDIR                 = 30,
    SYS_GETCWD                = 31,
    SYS_GETUID                = 32,
    SYS_GETEUID               = 33,
    SYS_GETGID                = 34,
    SYS_GETEGID               = 35,
    SYS_SETUID                = 36,
    SYS_SETEUID               = 37,
    SYS_SETGID                = 38,
    SYS_SETEGID               = 39,
    SYS_SETREUID              = 40,
    SYS_SETREGID              = 41,
    SYS_GETGROUPS             = 42,
    SYS_SETGROUPS             = 43,
    SYS_PROCESS_SNAPSHOT      = 44,
    SYS_GETSID                = 45,
    SYS_UNMOUNT               = 46,
    SYS_MOUNT                 = 47,
    SYS_GETRLIMIT             = 48,
    SYS_SETRLIMIT             = 49,
    SYS_SIGWAIT               = 50,
    SYS_SIGALTSTACK           = 51,
    SYS_GETPGID               = 52,
    SYS_GETPPID               = 53,
    SYS_THREAD_CANCEL         = 54,
    SYS_ALARM                 = 55,
    SYS_THREAD_CREATE_OWNED   = 56,
    SYS_THREAD_CANCEL_PENDING = 57,
    SYS_THREAD_EXISTS         = 58,
    SYS_THREAD_KILL           = 59,
    SYS_SIGPENDING            = 60,
    SYS_SIGTIMEDWAIT          = 61,
    SYS_CLOCK_GETRES          = 62,
    SYS_THREAD_GETATTR        = 63,
    SYS_MSYNC                 = 64,
    SYS_LSEEK                 = 65,
    SYS_UMASK                 = 66,
    SYS_SHM_OPEN              = 67,
    SYS_SHM_UNLINK            = 68,
    SYS_FCHDIR                = 69,
    SYS_UNAME                 = 70,
    SYS_DLMAP                 = 71,
    SYS_DLUNMAP               = 72,
    SYS_MODOPEN               = 73,
    SYS_MODLS                 = 74,
    SYS_MODSTAT               = 75,
    SYS_MODCLOSE              = 76,
    SYS_GETRANDOM             = 77,
    SYS_CHROOT                = 78,
    SYS_POWER                 = 79,
    SYS_THREAD_COUNT          = 80,
    SYS_SETRESUID             = 81,
    SYS_SETRESGID             = 82,
    SYS_TIMES                 = 83,
    SYS_SETITIMER             = 84,
    SYS_GETITIMER             = 85,
    SYS_PIVOT_ROOT            = 86,
    SYS_EPOLL_CREATE1         = 87,
    SYS_EPOLL_CTL             = 88,
    SYS_EPOLL_WAIT            = 89,
    SYS_EPOLL_PWAIT           = 90,
    /* memory residency: validated and accepted; without swap there is
     * nothing to evict, so they never change page contents */
    SYS_MLOCK      = 92,
    SYS_MUNLOCK    = 93,
    SYS_MLOCKALL   = 94,
    SYS_MUNLOCKALL = 95,
    SYS_MADVISE    = 96,
    /* queue a signal with a pointer-sized payload; pid selector as kill */
    SYS_SIGQUEUE = 97,
    SYS_SYSCTL   = 98,
    SYS_GETCPU   = 99,
};

/* System power operations for astia_power().  These values are part of the
 * stable ABI; ASTIA_POWER_SUSPEND means whole-system sleep, never a process
 * or thread sleep.  All operations require effective UID zero. */
enum {
    ASTIA_POWER_SHUTDOWN = 0,
    ASTIA_POWER_REBOOT   = 1,
    ASTIA_POWER_SUSPEND  = 2,
};

/* getrandom() accepts at most this many bytes in one call; larger requests
 * are rejected with EINVAL instead of being silently truncated. */
enum { ASTIA_GETRANDOM_MAX = 1024 * 1024 };

/* sysctl() access flags: exactly one of the two selects the operation.  The
 * length argument is in/out - the buffer capacity going in, the value size
 * coming out (also when a read reports -ENOSPC because the buffer was too
 * small). */
enum {
    SYSCTL_READ  = 1,
    SYSCTL_WRITE = 2,
};

/* ------------------------------------------------------------------ */
/* shared value types                                                  */
/* ------------------------------------------------------------------ */

typedef struct astia_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
} astia_timespec;

typedef struct astia_timeval {
    int64_t tv_sec;
    int64_t tv_usec;
} astia_timeval;

typedef struct astia_itimerval {
    astia_timeval it_interval;
    astia_timeval it_value;
} astia_itimerval;

enum {
    ASTIA_ITIMER_REAL    = 0,
    ASTIA_ITIMER_VIRTUAL = 1,
    ASTIA_ITIMER_PROF    = 2,
};

typedef struct astia_thread_stack_info {
    uint64_t stack_addr;
    uint64_t stack_size;
    uint32_t detached;
    uint32_t reserved;
} astia_thread_stack_info;

typedef struct astia_rlimit {
    uint64_t current;
    uint64_t maximum;
} astia_rlimit;

typedef struct astia_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
} astia_utsname;

/* Standard resource identifiers.  The kernel recognises every value below;
 * resources it cannot enforce report a documented default and reject changes
 * with -EPERM. */
enum {
    RLIMIT_CPU        = 0,
    RLIMIT_FSIZE      = 1,
    RLIMIT_DATA       = 2,
    RLIMIT_STACK      = 3,
    RLIMIT_CORE       = 4,
    RLIMIT_RSS        = 5,
    RLIMIT_NPROC      = 6,
    RLIMIT_NOFILE     = 7,
    RLIMIT_MEMLOCK    = 8,
    RLIMIT_AS         = 9,
    RLIMIT_LOCKS      = 10,
    RLIMIT_SIGPENDING = 11,
    RLIMIT_MSGQUEUE   = 12,
    RLIMIT_NICE       = 13,
    RLIMIT_RTPRIO     = 14,
    RLIMIT_RTTIME     = 15,
    RLIMIT_NLIMITS    = 16,
};

/* One bounded, point-in-time process record.  Names are kernel-owned snapshots;
 * callers must not assume they are paths or remain valid after the call. */
typedef struct astia_process_info {
    int32_t  pid;
    int32_t  ppid;
    int32_t  pgid;
    uint32_t uid;
    uint32_t gid;
    uint32_t state;
    uint32_t has_ctty;
    char     ctty[32];
    char     name[32];
} astia_process_info;

enum {
    ASTIA_PROCESS_FRESH    = 0,
    ASTIA_PROCESS_RUNNABLE = 1,
    ASTIA_PROCESS_STOPPING = 2,
    ASTIA_PROCESS_STOPPED  = 3,
    ASTIA_PROCESS_ZOMBIE   = 4,
    ASTIA_PROCESS_DEAD     = 5,
};

enum { ASTIA_PROCESS_SNAPSHOT_MAX = 64 };

/* CPU accounting for the calling process, sampled by the 100 Hz timer.  All
 * counters are in kernel ticks (tick_hz per second).  cutime_ticks and
 * cstime_ticks are always zero: the kernel discards a reaped child's thread
 * records and does not retain cumulative child accounting. */
typedef struct astia_tms {
    uint64_t elapsed_ticks;
    uint64_t utime_ticks;
    uint64_t stime_ticks;
    uint64_t cutime_ticks;
    uint64_t cstime_ticks;
    uint32_t tick_hz;
    uint32_t reserved;
} astia_tms;

/* ------------------------------------------------------------------ */
/* dynamic library mapping                                             */
/* ------------------------------------------------------------------ */

/* Returned by dlmap.  `base` is the load bias and the dlunmap handle:
 * every segment of the image sits at base + its PT_LOAD p_vaddr.  The
 * program headers are visible at `phdr`, so a userspace linker can walk
 * PT_DYNAMIC/PT_TLS itself without re-reading the file.
 */
typedef struct astia_dl_info {
    uint32_t size;    /* sizeof(astia_dl_info) */
    uint32_t version; /* ASTIA_DL_INFO_VERSION */
    uint64_t base;
    uint64_t span;
    uint64_t entry;
    uint64_t phdr;
    uint32_t phnum;
    uint32_t phent;
    uint32_t flags; /* reserved, 0 */
    uint32_t reserved;
} astia_dl_info;

enum { ASTIA_DL_INFO_VERSION = 1 };

/* dlmap flags (reserved; must be 0 for now) */
enum { ASTIA_DL_MAP_SHARED = 0 };

/* ------------------------------------------------------------------ */
/* module management                                                   */
/* ------------------------------------------------------------------ */

/* Every module is addressed by a stable slot/generation pair.  A slot is
 * never reused with its old generation, so a stale handle deterministically
 * reports -ENOENT instead of aliasing a later module.  `reserved` must be
 * zero. */
typedef struct astia_module_id {
    uint32_t slot;
    uint32_t reserved;
    uint64_t generation;
} astia_module_id;

#define ASTIA_MODULE_SLOT_NONE 0xffffffffu

enum {
    ASTIA_MODULE_NAME_MAX         = 64,
    ASTIA_MODULE_PATH_MAX         = 64,
    ASTIA_MODULE_MAX_DEPENDENCIES = 8,
    ASTIA_MODULE_LIST_MAX         = 16,
};

enum {
    ASTIA_MODULE_INFO_VERSION = 1,
    ASTIA_MODULE_LIST_VERSION = 1,
    ASTIA_MODULE_STAT_VERSION = 1,
};

/* Open flags.  By default the entrypoint runs before modopen returns.
 * ASTIA_MODULE_OPEN_NO_START only loads and publishes the image.
 * Creating a resident module is boot policy, not a userspace request. */
enum {
    ASTIA_MODULE_OPEN_NONE     = 0,
    ASTIA_MODULE_OPEN_NO_START = 1,
};

/* Published module lifecycle state.  Loading/unloading slots are not
 * published and therefore never appear in a list or stat result. */
enum {
    ASTIA_MODULE_STATE_LOADED  = 0,
    ASTIA_MODULE_STATE_RUNNING = 1,
    ASTIA_MODULE_STATE_EXITING = 2,
};

/* Capability and liveness flags of one snapshot. */
enum {
    ASTIA_MODULE_FLAG_RUNNING     = 1u << 0,
    ASTIA_MODULE_FLAG_INITIALIZED = 1u << 1,
    ASTIA_MODULE_FLAG_RESIDENT    = 1u << 2,
    ASTIA_MODULE_FLAG_QUIESCING   = 1u << 3,
    ASTIA_MODULE_FLAG_UNLOADABLE  = 1u << 4,
};

/* One dependency edge.  `flags` is reserved and currently zero. */
typedef struct astia_module_dependency {
    astia_module_id id;
    uint32_t        flags;
    uint32_t        reserved;
} astia_module_dependency;

/* One bounded module list entry.  `size` is sizeof(astia_module_record) and
 * `version` is ASTIA_MODULE_INFO_VERSION.  `name` is always NUL-terminated. */
typedef struct astia_module_record {
    uint32_t        size;
    uint32_t        version;
    astia_module_id id;
    uint32_t        state;
    uint32_t        flags;
    uint64_t        image_size;
    uint32_t        active_refs;
    uint32_t        dependent_count;
    uint32_t        dependency_count;
    uint32_t        reserved;
    char            name[ASTIA_MODULE_NAME_MAX];
} astia_module_record;

/* Result of astia_modls().  `count` is the number of records written;
 * `total` is the number of published modules at snapshot time.  A caller can
 * pass capacity 0 and a null records pointer to learn `total` first. */
typedef struct astia_module_list_info {
    uint32_t size;
    uint32_t version;
    uint32_t count;
    uint32_t total;
    uint32_t capacity;
    uint32_t reserved;
} astia_module_list_info;

/* One stable module snapshot.  `dependency_count` is the total number of
 * stored edges; `dependencies_written` is how many were copied into the
 * bounded inline array. */
typedef struct astia_module_stat {
    uint32_t                size;
    uint32_t                version;
    astia_module_id         id;
    uint32_t                state;
    uint32_t                flags;
    uint64_t                image_size;
    uint32_t                active_refs;
    uint32_t                dependent_count;
    uint32_t                dependency_count;
    uint32_t                dependencies_written;
    char                    name[ASTIA_MODULE_NAME_MAX];
    astia_module_dependency dependencies[ASTIA_MODULE_MAX_DEPENDENCIES];
} astia_module_stat;

/* ------------------------------------------------------------------ */
/* constants for the direct-call flag words                            */
/* ------------------------------------------------------------------ */

/* mmap prot/flags */
enum {
    PROT_NONE  = 0,
    PROT_READ  = 1u << 0,
    PROT_WRITE = 1u << 1,
    PROT_EXEC  = 1u << 2,
};

enum {
    MAP_SHARED    = 0x01,
    MAP_PRIVATE   = 0x02,
    MAP_FIXED     = 0x10,
    MAP_ANONYMOUS = 0x20,   /* fd = -1, offset = 0 */
    MAP_NORESERVE = 0x4000, /* anonymous mappings defer physical frames */
    MAP_STACK     = 0x20000,
};

enum {
    ASTIA_SHM_O_RDONLY = 0x0000,
    ASTIA_SHM_O_WRONLY = 0x0001,
    ASTIA_SHM_O_RDWR   = 0x0002,
    ASTIA_SHM_O_CREAT  = 0x0040,
    ASTIA_SHM_O_EXCL   = 0x0080,
    ASTIA_SHM_O_TRUNC  = 0x0200,
};

enum {
    MS_ASYNC      = 0x01,
    MS_INVALIDATE = 0x02,
    MS_SYNC       = 0x04,
};

/* mlockall() flags */
#ifndef MCL_CURRENT
#define MCL_CURRENT 1
#define MCL_FUTURE 2
#define MCL_ONFAULT 4
#endif

/* madvise() advice.  The kernel validates the range and treats every
 * accepted advice as a hint.  MADV_DONTNEED cannot discard pages: eager
 * mappings have no read-fault repopulation path, so contents are kept,
 * which advisory semantics permit. */
#ifndef MADV_NORMAL
#define MADV_NORMAL 0
#define MADV_RANDOM 1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED 3
#define MADV_DONTNEED 4
#define MADV_FREE 8
#define MADV_DOFORK 10
#define MADV_DONTFORK 11
#define MADV_DONTDUMP 16
#define MADV_DODUMP 17
#endif

/* clocks */
enum {
    CLOCK_MONOTONIC = 0,
    CLOCK_REALTIME  = 1,
    CLOCK_BOOTTIME  = 2,
};

/* futex ops (WAIT may sleep, WAKE never does).  Unflagged operations use
 * shared MAP_SHARED backing identity/page/word keys; PRIVATE operations use
 * the calling process and virtual address.  The futex word must be 4-byte
 * aligned.  A WAIT timeout is an absolute CLOCK_MONOTONIC astia_timespec. */
enum {
    FUTEX_WAIT                    = 0,
    FUTEX_WAKE                    = 1,
    FUTEX_PRIVATE_FLAG            = 128,
    FUTEX_WAIT_PRIVATE            = 128,
    FUTEX_WAKE_PRIVATE            = 129,
    FUTEX_CANCELABLE_FLAG         = 256,
    FUTEX_WAIT_CANCELABLE_PRIVATE = 384,
};

/* standard streams */
enum { STDIN = 0, STDOUT = 1, STDERR = 2 };

/* ------------------------------------------------------------------ */
/* raw trap                                                            */
/*                                                                     */
/* Argument order follows the x86_64 syscall convention                */
/* (rdi, rsi, rdx, r10, r8, r9); aarch64 uses x0..x5.                  */
/* ------------------------------------------------------------------ */

#include <astia/arch/raw_syscall.h>

/* ------------------------------------------------------------------ */
/* typed wrappers for the direct (never-blocking) calls                */
/* ------------------------------------------------------------------ */

static inline long astia_mmap(void* addr, uint64_t len, uint32_t prot, uint32_t flags,
                              int32_t fd, int64_t off) {
    return astia_raw6(SYS_MMAP, (long) addr, (long) len, (long) prot, (long) flags,
                      (long) fd, (long) off);
}

static inline long astia_munmap(void* addr, uint64_t len) {
    return astia_raw6(SYS_MUNMAP, (long) addr, (long) len, 0, 0, 0, 0);
}

static inline long astia_mprotect(void* addr, uint64_t len, uint32_t prot) {
    return astia_raw6(SYS_MPROTECT, (long) addr, (long) len, (long) prot, 0, 0, 0);
}

static inline long astia_msync(void* addr, uint64_t len, uint32_t flags) {
    return astia_raw6(SYS_MSYNC, (long) addr, (long) len, (long) flags, 0, 0, 0);
}

/* Memory residency.  mlock/mlockall validate the named range (or flags) and
 * succeed: the kernel has no swap, so a present page cannot be evicted
 * anyway.  Ranges are rounded to pages like Linux; a page-aligned zero length
 * is a successful no-op.  A range with an unmapped hole fails with -ENOMEM,
 * as POSIX specifies, and a finite RLIMIT_MEMLOCK bounds mlock.  munlock only
 * validates the range - it does not require it to be locked.  madvise accepts
 * the hint advices (MADV_*) and rejects unknown ones with -EINVAL. */
static inline long astia_mlock(const void* addr, uint64_t len) {
    return astia_raw6(SYS_MLOCK, (long) addr, (long) len, 0, 0, 0, 0);
}

static inline long astia_munlock(const void* addr, uint64_t len) {
    return astia_raw6(SYS_MUNLOCK, (long) addr, (long) len, 0, 0, 0, 0);
}

static inline long astia_mlockall(uint32_t flags) {
    return astia_raw6(SYS_MLOCKALL, (long) flags, 0, 0, 0, 0, 0);
}

static inline long astia_munlockall(void) {
    return astia_raw6(SYS_MUNLOCKALL, 0, 0, 0, 0, 0, 0);
}

static inline long astia_madvise(void* addr, uint64_t len, uint32_t advice) {
    return astia_raw6(SYS_MADVISE, (long) addr, (long) len, (long) advice, 0, 0, 0);
}

/* Read or write the kernel tunable named by `path`.  `len` is in/out: on
 * write it carries the input length, on read the buffer capacity; the kernel
 * always stores the value size back.  Exactly one of SYSCTL_READ/SYSCTL_WRITE
 * must be set. */
static inline long astia_sysctl(const char* path, void* value, uint64_t* len,
                                uint32_t flags) {
    return astia_raw6(SYS_SYSCTL, (long) path, (long) value, (long) len, (long) flags, 0,
                      0);
}

static inline long astia_umask(uint32_t mode) {
    return astia_raw6(SYS_UMASK, (long) mode, 0, 0, 0, 0, 0);
}

/* Fill at most ASTIA_GETRANDOM_MAX bytes from the kernel CSPRNG.  Only
 * flags == 0 is accepted: the pool seeds at first use and never blocks, so
 * there is no EINTR path, and an unavailable seed is EAGAIN rather than a
 * weak fallback.  On success the result is the number of bytes written; it
 * may be positive but shorter than length when a failure occurs after part
 * of the request has been copied.  /dev/urandom exposes the same stream;
 * /dev/random is intentionally not provided. */
static inline long astia_getrandom(void* buffer, uint64_t length, uint32_t flags) {
    return astia_raw6(SYS_GETRANDOM, (long) buffer, (long) length, (long) flags, 0, 0, 0);
}

static inline long astia_shm_open(const char* name, int flags, uint32_t mode) {
    return astia_raw6(SYS_SHM_OPEN, (long) name, (long) flags, (long) mode, 0, 0, 0);
}

static inline long astia_shm_unlink(const char* name) {
    return astia_raw6(SYS_SHM_UNLINK, (long) name, 0, 0, 0, 0, 0);
}

/* Maps the ELF image open at `fd` into the calling process at a
 * kernel-chosen base shared by every process.  Read-only text is shared
 * physically; writable segments are copy-on-write.  Returns the load
 * bias (the dlunmap handle) or a negative error.
 *
 * Symbol relocations (GLOB_DAT/JUMP_SLOT/64) are left unapplied: the
 * caller is the loader and must resolve them before entering the image. */
static inline long astia_dlmap(int32_t fd, uint32_t flags, astia_dl_info* info) {
    return astia_raw6(SYS_DLMAP, (long) fd, (long) flags, (long) info, 0, 0, 0);
}

static inline long astia_dlunmap(uint64_t base) {
    return astia_raw6(SYS_DLUNMAP, (long) base, 0, 0, 0, 0, 0);
}

/* Loads and publishes the kernel module image at `path`.  Resolution,
 * permission checks, file type, ELF class and dependency pinning all happen
 * before publication; a failure leaves no visible module.  Root only. */
static inline long astia_modopen(const char* path, uint32_t flags, astia_module_id* out) {
    return astia_raw6(SYS_MODOPEN, (long) path, (long) flags, (long) out, 0, 0, 0);
}

/* Copies up to `capacity` bounded module records and always reports the
 * total published count through `info`.  Root only. */
static inline long astia_modls(astia_module_record* records, uint32_t capacity,
                               astia_module_list_info* info) {
    return astia_raw6(SYS_MODLS, (long) records, (long) capacity, (long) info, 0, 0, 0);
}

/* Copies one stable module snapshot, including its bounded dependency
 * list.  Root only. */
static inline long astia_modstat(const astia_module_id* id, astia_module_stat* out) {
    return astia_raw6(SYS_MODSTAT, (long) id, (long) out, 0, 0, 0, 0);
}

/* Quiesces and unloads a module, waiting for active references and
 * dependents to drain.  Running and resident modules are rejected.  Root
 * only. */
static inline long astia_modclose(const astia_module_id* id) {
    return astia_raw6(SYS_MODCLOSE, (long) id, 0, 0, 0, 0, 0);
}

static inline long astia_lseek(int32_t fd, int64_t offset, int32_t whence) {
    return astia_raw6(SYS_LSEEK, (long) fd, (long) offset, (long) whence, 0, 0, 0);
}

static inline long astia_getrlimit(int32_t resource, astia_rlimit* limit) {
    return astia_raw6(SYS_GETRLIMIT, (long) resource, (long) limit, 0, 0, 0, 0);
}

static inline long astia_setrlimit(int32_t resource, const astia_rlimit* limit) {
    return astia_raw6(SYS_SETRLIMIT, (long) resource, (long) limit, 0, 0, 0, 0);
}

static inline long astia_clock_gettime(uint32_t clock_id, astia_timespec* out) {
    return astia_raw6(SYS_CLOCK_GETTIME, (long) clock_id, (long) out, 0, 0, 0, 0);
}

static inline long astia_clock_getres(uint32_t clock_id, astia_timespec* out) {
    return astia_raw6(SYS_CLOCK_GETRES, (long) clock_id, (long) out, 0, 0, 0, 0);
}

static inline long astia_clock_settime(uint32_t clock_id, const astia_timespec* value) {
    return astia_raw6(SYS_CLOCK_SETTIME, (long) clock_id, (long) value, 0, 0, 0, 0);
}

ASTIA_NORETURN static inline void astia_exit(int32_t status) {
    (void) astia_raw6(SYS_EXIT, (long) status, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

static inline long astia_yield(void) {
    return astia_raw6(SYS_YIELD, 0, 0, 0, 0, 0, 0);
}

static inline long astia_getpid(void) {
    return astia_raw6(SYS_GETPID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_getppid(void) {
    return astia_raw6(SYS_GETPPID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_gettid(void) {
    return astia_raw6(SYS_GETTID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_sigaltstack(const astia_stack_t* stack,
                                     astia_stack_t*       old_stack) {
    return astia_raw6(SYS_SIGALTSTACK, (long) stack, (long) old_stack, 0, 0, 0, 0);
}

static inline long astia_unmount(const char* target) {
    return astia_raw6(SYS_UNMOUNT, (long) target, 0, 0, 0, 0, 0);
}

static inline long astia_mount(const char* type, const char* target, const char* source) {
    return astia_raw6(SYS_MOUNT, (long) type, (long) target, (long) source, 0, 0, 0);
}

static inline long astia_getuid(void) {
    return astia_raw6(SYS_GETUID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_geteuid(void) {
    return astia_raw6(SYS_GETEUID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_getgid(void) {
    return astia_raw6(SYS_GETGID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_getegid(void) {
    return astia_raw6(SYS_GETEGID, 0, 0, 0, 0, 0, 0);
}

static inline long astia_setuid(uint32_t v) {
    return astia_raw6(SYS_SETUID, v, 0, 0, 0, 0, 0);
}

static inline long astia_seteuid(uint32_t v) {
    return astia_raw6(SYS_SETEUID, v, 0, 0, 0, 0, 0);
}

static inline long astia_setgid(uint32_t v) {
    return astia_raw6(SYS_SETGID, v, 0, 0, 0, 0, 0);
}

static inline long astia_setegid(uint32_t v) {
    return astia_raw6(SYS_SETEGID, v, 0, 0, 0, 0, 0);
}

static inline long astia_setreuid(uint32_t r, uint32_t e) {
    return astia_raw6(SYS_SETREUID, r, e, 0, 0, 0, 0);
}

static inline long astia_setregid(uint32_t r, uint32_t e) {
    return astia_raw6(SYS_SETREGID, r, e, 0, 0, 0, 0);
}

static inline long astia_setresuid(uint32_t r, uint32_t e, uint32_t s) {
    return astia_raw6(SYS_SETRESUID, r, e, s, 0, 0, 0);
}

static inline long astia_setresgid(uint32_t r, uint32_t e, uint32_t s) {
    return astia_raw6(SYS_SETRESGID, r, e, s, 0, 0, 0);
}

/* Read elapsed ticks and this process's accumulated user/system CPU ticks.
 * NULL is a valid output for callers that only want the elapsed value. */
static inline long astia_times(astia_tms* output) {
    return astia_raw6(SYS_TIMES, (long) output, 0, 0, 0, 0, 0);
}

static inline long astia_getgroups(int32_t n, uint32_t* g) {
    return astia_raw6(SYS_GETGROUPS, n, (long) g, 0, 0, 0, 0);
}

static inline long astia_setgroups(int32_t n, const uint32_t* g) {
    return astia_raw6(SYS_SETGROUPS, n, (long) g, 0, 0, 0, 0);
}

static inline long astia_process_snapshot(astia_process_info* out, uint32_t capacity) {
    return astia_raw6(SYS_PROCESS_SNAPSHOT, (long) out, (long) capacity, 0, 0, 0, 0);
}

static inline long astia_getpgrp(void) {
    return astia_raw6(SYS_GETPGRP, 0, 0, 0, 0, 0, 0);
}

static inline long astia_getpgid(int32_t pid) {
    return astia_raw6(SYS_GETPGID, (long) pid, 0, 0, 0, 0, 0);
}

static inline long astia_setpgid(int32_t pid, int32_t pgid) {
    return astia_raw6(SYS_SETPGID, (long) pid, (long) pgid, 0, 0, 0, 0);
}

static inline long astia_setsid(void) {
    return astia_raw6(SYS_SETSID, 0, 0, 0, 0, 0, 0);
}

/* pid == 0 selects the caller; a positive PID selects that process. */
static inline long astia_getsid(int32_t pid) {
    return astia_raw6(SYS_GETSID, (long) pid, 0, 0, 0, 0, 0);
}

static inline long astia_alarm(uint32_t seconds) {
    return astia_raw6(SYS_ALARM, (long) seconds, 0, 0, 0, 0, 0);
}

static inline long astia_setitimer(int32_t which, const astia_itimerval* value,
                                   astia_itimerval* old_value) {
    return astia_raw6(SYS_SETITIMER, (long) which, (long) value, (long) old_value, 0, 0,
                      0);
}

static inline long astia_getitimer(int32_t which, astia_itimerval* value) {
    return astia_raw6(SYS_GETITIMER, (long) which, (long) value, 0, 0, 0, 0);
}

static inline long astia_kill(int32_t pid, int32_t signal) {
    return astia_raw6(SYS_KILL, (long) pid, (long) signal, 0, 0, 0, 0);
}

static inline long astia_sigaction(int32_t signal, const astia_sigaction_t* next,
                                   astia_sigaction_t* old) {
    return astia_raw6(SYS_SIGACTION, (long) signal, (long) next, (long) old, 0, 0, 0);
}

static inline long astia_sigprocmask(int32_t how, const astia_sigset_t* set,
                                     astia_sigset_t* old) {
    return astia_raw6(SYS_SIGPROCMASK, (long) how, (long) set, (long) old, 0, 0, 0);
}

static inline long astia_sigwait(const astia_sigset_t* set, int32_t* signal) {
    return astia_raw6(SYS_SIGWAIT, (long) set, (long) signal, 0, 0, 0, 0);
}

static inline long astia_sigtimedwait(const astia_sigset_t* set, astia_siginfo_t* info,
                                      const astia_timespec* timeout) {
    return astia_raw6(SYS_SIGTIMEDWAIT, (long) set, (long) info, (long) timeout, 0, 0, 0);
}

/* Queue `value` with the signal instead of coalescing it.  A full target
 * queue reports -EAGAIN; the pid selector follows kill(). */
static inline long astia_sigqueue(int32_t pid, int32_t signal, astia_sigval_t value) {
    return astia_raw6(SYS_SIGQUEUE, (long) pid, (long) signal, (long) value.sival_ptr, 0,
                      0, 0);
}

/* pid > 0: wait for that child; pid == -1: any child.  On success the
 * reaped pid is returned and *status (if non-null) receives the exit
 * status.  May block. */
static inline long astia_waitpid_options(int32_t pid, int32_t* status, uint32_t options) {
    return astia_raw6(SYS_WAITPID, (long) pid, (long) status, (long) options, 0, 0, 0);
}

static inline long astia_waitpid(int32_t pid, int32_t* status) {
    return astia_waitpid_options(pid, status, 0);
}

static inline long astia_chdir(const char* path) {
    return astia_raw6(SYS_CHDIR, (long) path, 0, 0, 0, 0, 0);
}

static inline long astia_chroot(const char* path) {
    return astia_raw6(SYS_CHROOT, (long) path, 0, 0, 0, 0, 0);
}

/* Make new_root the filesystem root and move the current root, with every
 * mount below it, underneath put_old.  Requires effective UID zero; the caller
 * must own the filesystem root (root is "/"). */
static inline long astia_pivot_root(const char* new_root, const char* put_old) {
    return astia_raw6(SYS_PIVOT_ROOT, (long) new_root, (long) put_old, 0, 0, 0, 0);
}

/* Request a whole-system power transition.  Shutdown enters the ordered ACPI S5
 * path; reboot runs the ordered shutdown tiers and uses a validated FADT reset
 * register as the final action; suspend is reserved but always reports
 * -ENOTSUP. */
static inline long astia_power(uint32_t operation) {
    return astia_raw6(SYS_POWER, (long) operation, 0, 0, 0, 0, 0);
}

static inline long astia_fchdir(int fd) {
    return astia_raw6(SYS_FCHDIR, (long) fd, 0, 0, 0, 0, 0);
}

static inline long astia_getcwd(char* buffer, uint64_t length) {
    return astia_raw6(SYS_GETCWD, (long) buffer, (long) length, 0, 0, 0, 0);
}

static inline long astia_uname(astia_utsname* output) {
    return astia_raw6(SYS_UNAME, (long) output, 0, 0, 0, 0, 0);
}

/* Create a process from the executable at `path`, streaming ELF reads through
 * the asynchronous VFS and materializing the NULL-terminated argv/envp
 * vectors on its stack (a null vector means empty).  Returns after the child
 * is published, not after it exits; pair it with astia_waitpid. */
static inline long astia_spawnve(const char* path, char* const argv[],
                                 char* const envp[]) {
    return astia_raw6(SYS_SPAWNVE, (long) path, (long) argv, (long) envp, 0, 0, 0);
}

/* Duplicate the calling address space copy-on-write.  Returns 0 in the
 * child — which resumes exactly where the parent called, with rax = 0
 * — and the child's pid in the parent; negative error code otherwise.
 * Every mapping is shared until either side writes it. */
static inline long astia_fork(void) {
    return astia_raw6(SYS_FORK, 0, 0, 0, 0, 0, 0);
}

static inline long astia_futex(uint64_t* addr, uint32_t op, uint32_t val,
                               const astia_timespec* timeout, uint32_t val2,
                               void* addr2) {
    return astia_raw6(SYS_FUTEX, (long) addr, (long) op, (long) val, (long) timeout,
                      (long) val2, (long) addr2);
}

static inline long astia_thread_create(void (*entry)(void*), void* stack_top,
                                       void* argument) {
    return astia_raw6(SYS_THREAD_CREATE, (long) (uintptr_t) entry, (long) stack_top,
                      (long) argument, 0, 0, 0);
}

static inline long astia_thread_create2(void (*entry)(void*, void*), void* stack_top,
                                        void* argument0, void* argument1,
                                        void* stack_addr, uint64_t stack_size) {
    return astia_raw6(SYS_THREAD_CREATE2, (long) (uintptr_t) entry, (long) stack_top,
                      (long) argument0, (long) argument1, (long) stack_addr,
                      (long) stack_size);
}

static inline long astia_thread_create_owned(void (*entry)(void*, void*), void* stack_top,
                                             void* argument0, void* argument1,
                                             void* stack_addr, uint64_t stack_size) {
    return astia_raw6(SYS_THREAD_CREATE_OWNED, (long) (uintptr_t) entry, (long) stack_top,
                      (long) argument0, (long) argument1, (long) stack_addr,
                      (long) stack_size);
}

static inline long astia_thread_getattr(uint32_t tid, astia_thread_stack_info* output) {
    return astia_raw6(SYS_THREAD_GETATTR, (long) tid, (long) output, 0, 0, 0, 0);
}

static inline long astia_thread_cancel(uint32_t tid) {
    return astia_raw6(SYS_THREAD_CANCEL, (long) tid, 0, 0, 0, 0, 0);
}

static inline long astia_thread_cancel_pending(void) {
    return astia_raw6(SYS_THREAD_CANCEL_PENDING, 0, 0, 0, 0, 0, 0);
}

static inline long astia_thread_exists(uint32_t tid) {
    return astia_raw6(SYS_THREAD_EXISTS, (long) tid, 0, 0, 0, 0, 0);
}

/* Number of live threads in the calling process, including the caller. */
static inline long astia_thread_count(void) {
    return astia_raw6(SYS_THREAD_COUNT, 0, 0, 0, 0, 0, 0);
}

static inline long astia_thread_kill(uint32_t tid, int32_t signal) {
    return astia_raw6(SYS_THREAD_KILL, (long) tid, (long) signal, 0, 0, 0, 0);
}

static inline long astia_sigpending(astia_sigset_t* set) {
    return astia_raw6(SYS_SIGPENDING, (long) set, 0, 0, 0, 0, 0);
}

static inline void astia_thread_exit(void* result) {
    (void) astia_raw6(SYS_THREAD_EXIT, (long) result, 0, 0, 0, 0, 0);

    for (;;) {
    }
}

static inline long astia_thread_join(uint32_t tid, void** result) {
    return astia_raw6(SYS_THREAD_JOIN, (long) tid, (long) result, 0, 0, 0, 0);
}

static inline long astia_thread_detach(uint32_t tid) {
    return astia_raw6(SYS_THREAD_DETACH, (long) tid, 0, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------ */
/* epoll                                                               */
/* ------------------------------------------------------------------ */

#define ASTIA_EPOLL_CLOEXEC 0x080000

enum {
    ASTIA_EPOLL_CTL_ADD = 1,
    ASTIA_EPOLL_CTL_DEL = 2,
    ASTIA_EPOLL_CTL_MOD = 3,
};

#define ASTIA_EPOLLIN 0x00000001u
#define ASTIA_EPOLLPRI 0x00000002u
#define ASTIA_EPOLLOUT 0x00000004u
#define ASTIA_EPOLLERR 0x00000008u
#define ASTIA_EPOLLHUP 0x00000010u
#define ASTIA_EPOLLRDNORM 0x00000040u
#define ASTIA_EPOLLRDBAND 0x00000080u
#define ASTIA_EPOLLWRNORM 0x00000100u
#define ASTIA_EPOLLWRBAND 0x00000200u
#define ASTIA_EPOLLMSG 0x00000400u
#define ASTIA_EPOLLRDHUP 0x00002000u
#define ASTIA_EPOLLONESHOT (1u << 30)
#define ASTIA_EPOLLET (1u << 31)

struct astia_epoll_event {
    uint32_t events;
    uint64_t data;
} __attribute__((packed));

static inline long astia_epoll_create1(int flags) {
    return astia_raw6(SYS_EPOLL_CREATE1, (long) flags, 0, 0, 0, 0, 0);
}

static inline long astia_epoll_ctl(int epfd, int operation, int fd,
                                   const struct astia_epoll_event* event) {
    return astia_raw6(SYS_EPOLL_CTL, (long) epfd, (long) operation, (long) fd,
                      (long) event, 0, 0);
}

static inline long astia_epoll_wait(int epfd, struct astia_epoll_event* events,
                                    int maxevents, int timeout) {
    return astia_raw6(SYS_EPOLL_WAIT, (long) epfd, (long) events, (long) maxevents,
                      (long) timeout, 0, 0);
}

static inline long astia_epoll_pwait(int epfd, struct astia_epoll_event* events,
                                     int maxevents, int timeout, const void* sigmask) {
    return astia_raw6(SYS_EPOLL_PWAIT, (long) epfd, (long) events, (long) maxevents,
                      (long) timeout, (long) sigmask, 0);
}

#ifdef __cplusplus
} /* extern "C" */
#endif
