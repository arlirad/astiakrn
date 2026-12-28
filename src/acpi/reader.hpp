#pragma once

#include <astia/common.hpp>
#include <astia/mm/memory_map.hpp>

#include "tables.hpp"

namespace astia::acpi::detail {
    struct physical_reader {
        u64 identity_limit                             = 0;
        u64 mapped_limit                               = 0;
        u64 direct_limit                               = 0;
        u64 direct_base                                = 0;
        bool (*read_mapped)(void* context, u64 address, u8* destination,
                            usz length)                = nullptr;
        void*                 mapped_context           = nullptr;
        const mm::memory_map* memory                   = nullptr;
        bool (*direct_contains)(u64 address, u64 size) = nullptr;
    };

    /// True when [first, end) lies inside one firmware-described range that
    /// the arch direct map covers.  The direct map leaves undescribed holes
    /// unmapped (so a BAR can be mapped there), and a read must not follow a
    /// direct pointer into one.
    inline bool direct_map_covers(const mm::memory_map& map, u64 first, u64 end) {
        for (const auto& region : map) {
            if (!mm::direct_map_type(region.type))
                continue;

            u64 region_end = 0;

            if (!mm::region_end(region, region_end))
                continue;

            if (first >= region.base && end <= region_end)
                return true;
        }

        return false;
    }

    inline bool read_physical(void* context, u64 address, u8* destination, usz length) {
        const auto* reader = static_cast<const physical_reader*>(context);

        if (reader == nullptr || destination == nullptr || address > ~u64{0} - length)
            return false;

        const u64 end = address + length;

        if (end <= reader->identity_limit) {
            __builtin_memcpy(destination, reinterpret_cast<const void*>(address), length);

            return true;
        }

        const bool direct_range = reader->direct_contains == nullptr ||
                                  reader->direct_contains(address, length);

        if (end <= reader->mapped_limit && address <= ~u64{0} - reader->direct_base &&
            reader->memory != nullptr && direct_range &&
            direct_map_covers(*reader->memory, address, end)) {
            __builtin_memcpy(destination,
                             reinterpret_cast<const void*>(reader->direct_base + address),
                             length);

            return true;
        }

        if (end <= reader->direct_limit && reader->read_mapped != nullptr)
            return reader->read_mapped(reader->mapped_context, address, destination,
                                       length);

        return false;
    }

    inline memory_reader physical_memory_reader(physical_reader& reader) {
        return {
            &reader,
            read_physical,
        };
    }
} // namespace astia::acpi::detail
