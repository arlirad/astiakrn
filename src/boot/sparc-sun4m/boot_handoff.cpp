#include "boot_handoff.hpp"

#include <astia/mm/memory_map.hpp>

extern "C" char __image_start[];
extern "C" char __image_end[];

namespace astia::boot::sparc::sun4m {
    bool fill_boot_info(const boot_info& parsed, astia::boot::boot_info& out) {
        out = astia::boot::boot_info{};

        for (u32 index = 0; index < parsed.memory_count; ++index) {
            const memory_range& range = parsed.memory[index];

            if (!out.memory.try_add(range.base, range.size, mm::memory_type::usable))
                return false;
        }

        if (out.memory.count() == 0)
            return false;

        // The image, the PROM window and the on-board I/O window are not
        // general-purpose RAM: drivers map their own device pages and the
        // kernel image stays put.
        const u64 image_base = reinterpret_cast<u64>(__image_start);
        const u64 image_size = reinterpret_cast<u64>(__image_end) - image_base;

        (void) out.memory.try_add(image_base, image_size, mm::memory_type::reserved);

        return true;
    }
} // namespace astia::boot::sparc::sun4m
