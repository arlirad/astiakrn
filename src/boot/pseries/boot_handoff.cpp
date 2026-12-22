#include "boot_handoff.hpp"

#include <astia/common.hpp>
#include <astia/mm/memory_map.hpp>

extern "C" char __image_start[];
extern "C" char __image_end[];

namespace astia::boot::pseries {
    namespace {
        astia::boot::boot_info generic_info{};
    } // namespace

    boot_info& platform_information() {
        static boot_info value{};

        return value;
    }

    astia::boot::boot_info& published_boot_info() {
        return generic_info;
    }

    bool fill_boot_info(const boot_info& parsed, astia::boot::boot_info& out) {
        out = astia::boot::boot_info{};

        for (u32 index = 0; index < parsed.memory_count; ++index) {
            const memory_range& range = parsed.memory[index];

            if (range.size == 0)
                continue;

            if (!out.memory.try_add(range.base, range.size,
                                    astia::mm::memory_type::usable))
                return false;
        }

        // The firmware image stays owned by RTAS after the kernel is up.  The
        // device tree's memory "available" property should already exclude
        // it, but reserving it again is free (the map is coalesced later) and
        // protects the allocator if a firmware reports overlapping ranges.
        if (parsed.rtas_present && parsed.rtas_size != 0 &&
            !out.memory.try_add(parsed.rtas_base, parsed.rtas_size,
                                astia::mm::memory_type::reserved))
            return false;

        // The stage's own image (which contains the stack and the DTB
        // staging buffer) must not be handed to the frame allocator.
        const u64 image_start = reinterpret_cast<u64>(__image_start);
        const u64 image_end   = reinterpret_cast<u64>(__image_end);

        if (image_end > image_start &&
            !out.memory.try_add(image_start, image_end - image_start,
                                astia::mm::memory_type::reserved))
            return false;

        out.cmdline = parsed.cmdline[0] == '\0' ? nullptr : parsed.cmdline;
        // pseries has no ACPI: discovery is device-tree/RTAS driven.
        out.rsdp = 0;

        if (parsed.initrd_end > parsed.initrd_start) {
            out.initrd.paddr = parsed.initrd_start;
            out.initrd.size  = parsed.initrd_end - parsed.initrd_start;
        }

        return out.memory.count() != 0;
    }
} // namespace astia::boot::pseries
