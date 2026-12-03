#pragma once

// Firmware memory map: validation and the descriptor walk.
//
// Invariant: after validate_memory_map() returns memory_map_status::ok, every
// descriptor the walk reads lies inside the firmware-provided map buffer
// [base, base + size).  DescriptorSize is at least sizeof(memory_descriptor),
// MapSize is no larger than the buffer that was handed to firmware, and
// MapSize is an exact multiple of DescriptorSize, so the entry count is
// derived by division and can neither wrap nor read a partial descriptor.
//
// An empty map (MapSize == 0) is rejected: firmware always describes at least
// the memory it is running from, and a map that describes nothing cannot place
// the kernel in any usable range.

#include <astia/boot/efi_handoff.hpp>

#include "efi.hpp"

namespace astia::uki {
    inline constexpr unsigned long long page_bytes = 4096;

    /// Why validate_memory_map() refused a map.  Every value except `ok` is a
    /// firmware error the loader reports and does not boot on.
    enum class memory_map_status : unsigned int {
        ok = 0,
        /// MapSize == 0.
        empty,
        /// DescriptorSize < sizeof(efi::memory_descriptor), including zero.
        descriptor_too_small,
        /// MapSize exceeds the buffer or is not a multiple of DescriptorSize.
        size_inconsistent,
    };

    struct memory_map {
        const unsigned char* base        = nullptr;
        unsigned long long   size        = 0;
        unsigned long long   stride      = 0;
        unsigned long long   entry_count = 0;
    };

    /// Validate a map returned by GetMemoryMap() against the buffer that was
    /// given to it.  `buffer_size` is the capacity of `buffer`;
    /// `descriptor_size` is the stride firmware reported, which may exceed
    /// sizeof(memory_descriptor) and then carries firmware-private bytes.
    /// `result` is reset; on any status it echoes `map_size` and
    /// `descriptor_size` for the caller's error report, and only an `ok`
    /// status makes `base` and `entry_count` meaningful.
    memory_map_status validate_memory_map(const void*        buffer,
                                          unsigned long long buffer_size,
                                          unsigned long long map_size,
                                          unsigned long long descriptor_size,
                                          memory_map&        result);

    /// Descriptor `index` of a validated map.  The caller keeps index below
    /// entry_count; the returned pointer is the start of the descriptor.
    const efi::memory_descriptor* descriptor_at(const memory_map&  map,
                                                unsigned long long index);

    struct region_list {
        boot::efi_memory_region entries[boot::efi_handoff_max_regions]{};
        unsigned int            count = 0;

        bool add(unsigned long long base, unsigned long long size,
                 boot::efi_region_kind kind) {
            if (size == 0)
                return true;

            if (count != 0) {
                boot::efi_memory_region& last = entries[count - 1];

                if (last.kind == kind && last.base + last.size == base) {
                    last.size += size;

                    return true;
                }
            }

            if (count >= boot::efi_handoff_max_regions)
                return false;

            entries[count] = {base, size, kind, 0};

            ++count;

            return true;
        }
    };

    /// Walk a validated map into regions.  Returns false when a descriptor
    /// wraps a 64-bit range (page count or address overflow) or the list runs
    /// out of capacity; the list is unspecified then.
    bool build_regions(const memory_map& map, region_list& list);
} // namespace astia::uki
