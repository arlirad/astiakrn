#pragma once

#include <astia/boot/riscv64/virt.hpp>
#include <astia/common.hpp>

// Secondary-hart bring-up for the RISC-V virt port through the SBI HSM
// extension.  The secondaries install the boot hart's address space, take
// their own stack and park until the scheduler knows about them.
namespace astia::arch::riscv64::smp {
    inline constexpr u32 max_harts = 8;
    static_assert(max_harts == astia::boot::riscv64::virt::max_harts,
                  "RISC-V64 SMP limit must match the virt platform limit");

    /// Assign logical CPU indices from the device-tree hart ids: the hart
    /// this CPU booted on becomes index 0, the others follow in DTB order.
    /// `tp` holds the logical index while in S-mode.
    void configure(const u32* hart_ids, u32 hart_count, u32 boot_hart_id);

    /// Start every hart but the boot hart and wait (bounded) until each
    /// reports online.  True when every started hart came up.
    bool start_harts();

    /// Harts currently online, boot hart included.
    u32 online_harts();

    /// Logical CPUs assigned so far (boot hart included).
    u32 hart_count();

    /// Set by the scheduler init step once per-CPU scheduler state exists;
    /// the parked harts wait for it before entering their idle threads.
    void note_scheduler_ready();
    bool scheduler_ready();

    /// Kernel satp the secondary entry installs before touching C code.  It
    /// is global because the entry runs before paging is enabled.
    extern "C" u64 astia_secondary_satp;
} // namespace astia::arch::riscv64::smp
