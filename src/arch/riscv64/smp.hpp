#pragma once

#include <astia/common.hpp>

// Secondary-hart bring-up for the RISC-V virt port through the SBI HSM
// extension.  The secondaries install the boot hart's address space, take
// their own stack and park until the scheduler knows about them.
namespace astia::arch::riscv64::smp {
    /// Publish the hart count parsed from the device tree (boot hart
    /// included) before start_harts().
    void configure(u32 hart_count);

    /// Start harts 1..hart_count-1 and wait (bounded) until each reports
    /// online.  True when every started hart came up.
    bool start_harts();

    /// Harts currently online, boot hart included.
    u32 online_harts();

    /// Kernel satp the secondary entry installs before touching C code.  It
    /// is global because the entry runs before paging is enabled.
    extern "C" u64 astia_secondary_satp;
} // namespace astia::arch::riscv64::smp
