#include "boot_handoff.hpp"

namespace astia::boot::aarch64::virt {
    bool fill_boot_info(const boot_info& parsed, astia::boot::boot_info& out) {
        out = astia::boot::boot_info{};

        for (usz index = 0; index < parsed.memory.count(); ++index) {
            const mm::memory_region& region = parsed.memory[index];

            if (!out.memory.try_add(region.base, region.size, region.type))
                return false;
        }

        for (usz index = 0; index < parsed.reserved.count(); ++index) {
            const mm::memory_region& region = parsed.reserved[index];

            if (!out.memory.try_add(region.base, region.size, region.type))
                return false;
        }

        out.cmdline = parsed.cmdline[0] == '\0' ? nullptr : parsed.cmdline;

        if (parsed.initrd_end > parsed.initrd_start) {
            out.initrd.paddr = parsed.initrd_start;
            out.initrd.size  = parsed.initrd_end - parsed.initrd_start;
        }

        return out.memory.count() != 0;
    }
} // namespace astia::boot::aarch64::virt
