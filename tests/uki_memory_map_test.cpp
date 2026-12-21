#include "boot/efi/uki/memory_map.hpp"
#include "test.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {
    using bytes = std::vector<std::uint8_t>;
    using u32   = std::uint32_t;
    using u64   = std::uint64_t;

    constexpr u32 descriptor_size      = 40;
    constexpr u32 field_type           = 0;
    constexpr u32 field_physical_start = 8;
    constexpr u32 field_page_count     = 24;

    constexpr u64 max_page_count = ~0ull / astia::uki::page_bytes;

    struct descriptor_spec {
        astia::efi::memory_type type           = astia::efi::memory_type::reserved;
        u64                     physical_start = 0;
        u64                     page_count     = 1;
    };

    void put32(bytes& buffer, std::size_t offset, u32 value) {
        for (unsigned int index = 0; index < 4; ++index) {
            buffer[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void put64(bytes& buffer, std::size_t offset, u64 value) {
        for (unsigned int index = 0; index < 8; ++index) {
            buffer[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    bytes build_map(const std::vector<descriptor_spec>& descriptors, std::size_t stride) {
        bytes map(descriptors.size() * stride, 0);

        for (std::size_t index = 0; index < descriptors.size(); ++index) {
            const std::size_t offset = index * stride;

            put32(map, offset + field_type, static_cast<u32>(descriptors[index].type));
            put64(map, offset + field_physical_start, descriptors[index].physical_start);
            put64(map, offset + field_page_count, descriptors[index].page_count);
        }

        return map;
    }

    astia::uki::memory_map_status validate(const bytes& buffer, u64 map_size, u64 stride,
                                           astia::uki::memory_map& map) {
        return astia::uki::validate_memory_map(buffer.data(), buffer.size(), map_size,
                                               stride, map);
    }

    struct legacy_region {
        u64          base = 0;
        u64          size = 0;
        unsigned int type = 0;
    };

    struct legacy_result {
        unsigned long long         descriptors  = 0;
        unsigned long long         max_read_end = 0;
        std::vector<legacy_region> regions;
    };

    // Pre-fix build_regions(): trusts the stride and multiplies the page count
    // unchecked.  Kept to prove malformed fixtures are accepted (or read past
    // the map) by the old walk and refused by validate_memory_map() plus
    // build_regions().
    legacy_result legacy_build_regions(const std::uint8_t* base, u64 size, u64 stride) {
        legacy_result result;

        for (u64 offset = 0; offset + stride <= size; offset += stride) {
            const auto* descriptor =
                reinterpret_cast<const astia::efi::memory_descriptor*>(base + offset);

            ++result.descriptors;

            result.max_read_end = std::max<unsigned long long>(
                result.max_read_end, offset + sizeof(*descriptor));

            result.regions.push_back({descriptor->physical_start,
                                      descriptor->page_count * astia::uki::page_bytes,
                                      descriptor->type});
        }

        return result;
    }

    bool builds(const bytes& buffer, u64 map_size, u64 stride) {
        astia::uki::memory_map  map;
        astia::uki::region_list regions;

        if (validate(buffer, map_size, stride, map) != astia::uki::memory_map_status::ok)
            return false;

        return astia::uki::build_regions(map, regions);
    }
} // namespace

ASTIA_TEST(uki_memory_map_valid_map_builds_regions) {
    const bytes map_bytes =
        build_map({{astia::efi::memory_type::boot_services_code, 0x100000, 16},
                   {astia::efi::memory_type::conventional, 0x110000, 16},
                   {astia::efi::memory_type::reserved, 0x200000, 1},
                   {astia::efi::memory_type::acpi_reclaim, 0x300000, 2},
                   {astia::efi::memory_type::acpi_nvs, 0x320000, 1}},
                  descriptor_size);

    astia::uki::memory_map  map;
    astia::uki::region_list regions;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), descriptor_size, map) ==
                astia::uki::memory_map_status::ok);
    ASTIA_CHECK(map.base == map_bytes.data());
    ASTIA_CHECK(map.size == map_bytes.size());
    ASTIA_CHECK(map.stride == descriptor_size);
    ASTIA_CHECK(map.entry_count == 5);
    ASTIA_CHECK(astia::uki::build_regions(map, regions));
    ASTIA_CHECK(regions.count == 4);
    ASTIA_CHECK(regions.entries[0].base == 0x100000);
    ASTIA_CHECK(regions.entries[0].size == 32 * astia::uki::page_bytes);
    ASTIA_CHECK(regions.entries[0].kind == astia::boot::efi_region_kind::usable);
    ASTIA_CHECK(regions.entries[1].base == 0x200000);
    ASTIA_CHECK(regions.entries[1].size == astia::uki::page_bytes);
    ASTIA_CHECK(regions.entries[1].kind == astia::boot::efi_region_kind::reserved);
    ASTIA_CHECK(regions.entries[2].base == 0x300000);
    ASTIA_CHECK(regions.entries[2].kind == astia::boot::efi_region_kind::acpi_reclaim);
    ASTIA_CHECK(regions.entries[3].base == 0x320000);
    ASTIA_CHECK(regions.entries[3].kind == astia::boot::efi_region_kind::acpi_nvs);
}

ASTIA_TEST(uki_memory_map_accepts_stride_larger_than_descriptor) {
    bytes map_bytes = build_map({{astia::efi::memory_type::conventional, 0x400000, 4},
                                 {astia::efi::memory_type::mmio, 0x500000, 1}},
                                descriptor_size + 8);

    // The firmware-private tail must never be decoded as descriptor fields.
    for (std::size_t offset = descriptor_size; offset < map_bytes.size(); offset += 48) {
        for (unsigned int index = 0; index < 8; ++index) {
            map_bytes[offset + index] = 0xff;
        }
    }

    astia::uki::memory_map  map;
    astia::uki::region_list regions;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), descriptor_size + 8, map) ==
                astia::uki::memory_map_status::ok);
    ASTIA_CHECK(map.stride == descriptor_size + 8);
    ASTIA_CHECK(map.entry_count == 2);
    ASTIA_CHECK(astia::uki::build_regions(map, regions));
    ASTIA_CHECK(regions.count == 2);
    ASTIA_CHECK(regions.entries[0].base == 0x400000);
    ASTIA_CHECK(regions.entries[0].size == 4 * astia::uki::page_bytes);
    ASTIA_CHECK(regions.entries[1].base == 0x500000);
    ASTIA_CHECK(regions.entries[1].kind == astia::boot::efi_region_kind::mmio);
}

ASTIA_TEST(uki_memory_map_rejects_descriptor_size_below_struct) {
    for (u32 stride : {1u, 8u, 16u, 39u}) {
        const bytes map_bytes =
            build_map({{astia::efi::memory_type::conventional, 0x100000, 1},
                       {astia::efi::memory_type::conventional, 0x200000, 1}},
                      descriptor_size);

        astia::uki::memory_map map;

        ASTIA_CHECK(validate(map_bytes, map_bytes.size(), stride, map) ==
                    astia::uki::memory_map_status::descriptor_too_small);
        ASTIA_CHECK(map.entry_count == 0);
        ASTIA_CHECK(!builds(map_bytes, map_bytes.size(), stride));
    }
}

ASTIA_TEST(uki_memory_map_rejects_zero_descriptor_size) {
    const bytes map_bytes = build_map(
        {{astia::efi::memory_type::conventional, 0x100000, 1}}, descriptor_size);

    astia::uki::memory_map map;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), 0, map) ==
                astia::uki::memory_map_status::descriptor_too_small);
    ASTIA_CHECK(map.entry_count == 0);
}

ASTIA_TEST(uki_memory_map_rejects_map_size_beyond_buffer) {
    const bytes map_bytes =
        build_map({{astia::efi::memory_type::conventional, 0x100000, 1},
                   {astia::efi::memory_type::conventional, 0x200000, 1}},
                  descriptor_size);

    astia::uki::memory_map map;

    // NumberOfEntries * DescriptorSize = 3 * 40 > the 80-byte buffer.
    ASTIA_CHECK(validate(map_bytes, 3 * descriptor_size, descriptor_size, map) ==
                astia::uki::memory_map_status::size_inconsistent);
    ASTIA_CHECK(map.entry_count == 0);
    ASTIA_CHECK(!builds(map_bytes, 3 * descriptor_size, descriptor_size));
}

ASTIA_TEST(uki_memory_map_rejects_huge_entry_count) {
    const bytes map_bytes(3 * descriptor_size, 0);

    constexpr u64 huge_size = ~0ull - (~0ull % descriptor_size);

    astia::uki::memory_map map;

    ASTIA_CHECK(huge_size / descriptor_size * descriptor_size == huge_size);
    ASTIA_CHECK(validate(map_bytes, huge_size, descriptor_size, map) ==
                astia::uki::memory_map_status::size_inconsistent);
    ASTIA_CHECK(map.entry_count == 0);
    ASTIA_CHECK(!builds(map_bytes, huge_size, descriptor_size));
}

ASTIA_TEST(uki_memory_map_rejects_partial_trailing_descriptor) {
    const bytes map_bytes =
        build_map({{astia::efi::memory_type::conventional, 0x100000, 1},
                   {astia::efi::memory_type::conventional, 0x200000, 1}},
                  descriptor_size);

    astia::uki::memory_map map;

    // A map that claims 40 + 5 bytes ends in the middle of a descriptor.
    ASTIA_CHECK(validate(map_bytes, descriptor_size + 5, descriptor_size, map) ==
                astia::uki::memory_map_status::size_inconsistent);
    ASTIA_CHECK(map.entry_count == 0);
}

ASTIA_TEST(uki_memory_map_rejects_empty_map) {
    const bytes empty;
    bytes       padded(descriptor_size, 0);

    astia::uki::memory_map map;

    // Documented rule: MapSize == 0 is rejected, because a map that describes
    // no memory cannot place the kernel in a usable range.
    ASTIA_CHECK(validate(empty, 0, descriptor_size, map) ==
                astia::uki::memory_map_status::empty);
    ASTIA_CHECK(map.entry_count == 0);
    ASTIA_CHECK(validate(padded, 0, descriptor_size, map) ==
                astia::uki::memory_map_status::empty);
    ASTIA_CHECK(map.entry_count == 0);
}

ASTIA_TEST(uki_memory_map_rejects_page_count_overflow) {
    const bytes map_bytes =
        build_map({{astia::efi::memory_type::conventional, 0x100000, max_page_count + 1}},
                  descriptor_size);

    astia::uki::memory_map  map;
    astia::uki::region_list regions;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), descriptor_size, map) ==
                astia::uki::memory_map_status::ok);
    ASTIA_CHECK(!astia::uki::build_regions(map, regions));
}

ASTIA_TEST(uki_memory_map_rejects_wrapping_region) {
    const bytes map_bytes = build_map(
        {{astia::efi::memory_type::conventional, ~0ull - 0xfff, 1}}, descriptor_size);

    astia::uki::memory_map  map;
    astia::uki::region_list regions;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), descriptor_size, map) ==
                astia::uki::memory_map_status::ok);
    ASTIA_CHECK(!astia::uki::build_regions(map, regions));
}

ASTIA_TEST(uki_memory_map_rejects_region_capacity_overflow) {
    std::vector<descriptor_spec> descriptors;

    for (unsigned int index = 0; index <= astia::boot::efi_handoff_max_regions; ++index) {
        descriptors.push_back({astia::efi::memory_type::reserved, index * 0x2000ull, 1});
    }

    const bytes map_bytes = build_map(descriptors, descriptor_size);

    astia::uki::memory_map  map;
    astia::uki::region_list regions;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), descriptor_size, map) ==
                astia::uki::memory_map_status::ok);
    ASTIA_CHECK(!astia::uki::build_regions(map, regions));
}

ASTIA_TEST(uki_memory_map_negative_control_short_stride_reads_past_map) {
    // The backing store is larger than the map so the legacy walk's
    // out-of-map read stays inside the allocation while the test measures it.
    bytes backing(4 * descriptor_size * 4, 0xaa);

    put32(backing, 0, static_cast<u32>(astia::efi::memory_type::conventional));
    put64(backing, field_physical_start, 0x100000);
    put64(backing, field_page_count, 1);

    const u64 map_size = descriptor_size;
    const u64 stride   = 8;

    const legacy_result legacy = legacy_build_regions(backing.data(), map_size, stride);

    ASTIA_CHECK(legacy.descriptors == 5);
    ASTIA_CHECK(legacy.max_read_end == 4 * stride + descriptor_size);
    ASTIA_CHECK(legacy.max_read_end > map_size);

    astia::uki::memory_map map;

    ASTIA_CHECK(validate(backing, map_size, stride, map) ==
                astia::uki::memory_map_status::descriptor_too_small);
}

ASTIA_TEST(uki_memory_map_negative_control_entry_count_reads_past_buffer) {
    bytes backing(2 * descriptor_size * 3, 0xaa);

    put32(backing, 0, static_cast<u32>(astia::efi::memory_type::conventional));
    put64(backing, field_physical_start, 0x100000);
    put64(backing, field_page_count, 1);

    // Firmware claims three descriptors but only two fit in the buffer.
    const u64 buffer_size = 2 * descriptor_size;
    const u64 map_size    = 3 * descriptor_size;

    const legacy_result legacy =
        legacy_build_regions(backing.data(), map_size, descriptor_size);

    ASTIA_CHECK(legacy.descriptors == 3);
    ASTIA_CHECK(legacy.max_read_end == map_size);
    ASTIA_CHECK(legacy.max_read_end > buffer_size);

    astia::uki::memory_map map;

    ASTIA_CHECK(astia::uki::validate_memory_map(backing.data(), buffer_size, map_size,
                                                descriptor_size, map) ==
                astia::uki::memory_map_status::size_inconsistent);
}

ASTIA_TEST(uki_memory_map_negative_control_wrapping_page_count_accepted) {
    const u64 page_count = max_page_count + 1;

    const bytes map_bytes = build_map(
        {{astia::efi::memory_type::conventional, 0x100000, page_count}}, descriptor_size);

    const legacy_result legacy =
        legacy_build_regions(map_bytes.data(), map_bytes.size(), descriptor_size);

    ASTIA_CHECK(legacy.descriptors == 1);
    ASTIA_CHECK(legacy.regions.size() == 1);
    ASTIA_CHECK(legacy.regions[0].size == 0);
    ASTIA_CHECK(legacy.regions[0].type ==
                static_cast<u32>(astia::efi::memory_type::conventional));

    astia::uki::memory_map  map;
    astia::uki::region_list regions;

    ASTIA_CHECK(validate(map_bytes, map_bytes.size(), descriptor_size, map) ==
                astia::uki::memory_map_status::ok);
    ASTIA_CHECK(!astia::uki::build_regions(map, regions));
}
