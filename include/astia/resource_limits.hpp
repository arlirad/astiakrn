#pragma once

#include <astia/api/iovec.h>
#include <astia/common.hpp>

namespace astia::resource_limits {
    namespace abi {
        inline constexpr u32 syscall_table_capacity        = 128;
        inline constexpr u32 aio_ring_slots                = 64;
        inline constexpr u32 aio_ring_entries              = 64;
        inline constexpr u32 aio_parked_operations         = 64;
        inline constexpr usz aio_operation_bytes           = 0x7ffff000;
        inline constexpr u32 pci_bar_count                 = 6;
        inline constexpr u32 pci_capability_count          = 48;
        inline constexpr u32 pci_extended_capability_count = 32;
    }

    namespace policy {
        inline constexpr u32 process_count = 1024;
        /// Default and hard ceiling for RLIMIT_NPROC.  The registry itself is
        /// dynamic; this is a policy limit, not a fixed array size.
        inline constexpr u32 process_rlimit = 4096;
#if defined(__arm__)
        inline constexpr u32 threads_per_process = 64;
#else
        inline constexpr u32 threads_per_process = 4096;
#endif
        inline constexpr u32 process_waiters      = 4;
        inline constexpr u32 supplementary_groups = 16;
        /// execve/spawnve vectors: entry count and per-string limit, plus the
        /// argv+envp staging budget that backs the libc ARG_MAX (131072).
        inline constexpr u32 argv_entries = 256;
        inline constexpr u32 env_entries  = 256;
        // Linux MAX_ARG_STRLEN: a single argv/envp string may use the
        // whole staging budget.  4 KiB rejected ordinary shell recipes
        // (a configure command line passed to sh -c).
        inline constexpr usz spawn_string_bytes       = 128_kib;
        inline constexpr usz spawn_argument_bytes     = 128_kib;
        inline constexpr u32 process_file_descriptors = 64;
        inline constexpr u32 iovec_segments           = ASTIA_IOV_MAX;
        inline constexpr u32 pci_devices              = 256;
        inline constexpr u32 pci_resources            = 256;
        inline constexpr u32 pci_windows              = 4;
        inline constexpr u32 registered_drivers       = 32;
        inline constexpr u32 bound_devices            = 64;
        /// Tracked resources (IRQ, MSI-X, MMIO, DMA, device file, async) one
        /// driver binding can own at a time.
        inline constexpr u32 resources_per_binding = 16;
        inline constexpr u32 init_steps            = 128;
    }

    namespace queue {
        inline constexpr u32 aio_waiter_buckets = 32;
        // Rings are owned by their process and reclaimed with it. This is an
        // ABI-fixed queue capacity and does not track the configurable process
        // admission limit.
        inline constexpr u32 aio_ring_slots        = abi::aio_ring_slots;
        inline constexpr u32 aio_ring_entries      = abi::aio_ring_entries;
        inline constexpr u32 aio_parked_operations = abi::aio_parked_operations;
        inline constexpr u32 scheduler_runnable    = 32;
        inline constexpr u32 resume                = 256;
        inline constexpr u32 signal_waiters        = 16;
        /// Queued instances of realtime signals per target (thread or
        /// process).  SIGQUEUE_MAX in POSIX terms; a send past it is EAGAIN.
        inline constexpr u32 queued_signals = 32;
        inline constexpr u32 unix_datagrams = 32;
        inline constexpr u32 rcu_retired    = 256;
        inline constexpr u32 futex_waiters  = 64;
        inline constexpr u32 futex_buckets  = 4;
    }

    namespace coroutine {
        inline constexpr usz frame_slot_bytes = 2048;
        inline constexpr u32 frame_slots      = 32;
    }
} // namespace astia::resource_limits
