#include "boot_handoff.hpp"

#include <astia/common.hpp>
#include <astia/mm/memory_map.hpp>

extern "C" char __image_start[];
extern "C" char __image_end[];

namespace astia::boot::pseries {
    namespace {
        // Phase-1 bound: the early hash map covers this much physical memory,
        // so nothing above it may be published as usable to the frame
        // allocator.  Large-page mappings lift this later.
        constexpr u64 identity_limit = 64 * 1024 * 1024;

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

            if (range.size == 0 || range.base >= identity_limit)
                continue;

            u64 size = range.size;

            if (size > identity_limit - range.base)
                size = identity_limit - range.base;

            if (!out.memory.try_add(range.base, size, astia::mm::memory_type::usable))
                return false;
        }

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
