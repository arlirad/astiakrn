#pragma once

#include <astia/boot.hpp>

// Boot handoff shared between the early entry (which parses the device tree)
// and the generic init steps (which consume the result through ctx.info).
namespace astia::boot::riscv32::virt {
    void                    publish_boot_info(astia::boot::boot_info* info);
    astia::boot::boot_info* published_boot_info();
} // namespace astia::boot::riscv32::virt
