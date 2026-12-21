#include "memory_map.hpp"

namespace astia::uki {
    namespace {
        boot::efi_region_kind classify(unsigned int type) {
            switch (static_cast<efi::memory_type>(type)) {
            case efi::memory_type::conventional:
            case efi::memory_type::loader_code:
            case efi::memory_type::loader_data:
            case efi::memory_type::boot_services_code:
            case efi::memory_type::boot_services_data:
                return boot::efi_region_kind::usable;
            case efi::memory_type::acpi_reclaim:
                return boot::efi_region_kind::acpi_reclaim;
            case efi::memory_type::acpi_nvs:
                return boot::efi_region_kind::acpi_nvs;
            case efi::memory_type::mmio:
            case efi::memory_type::mmio_port_space:
                return boot::efi_region_kind::mmio;
            default:
                return boot::efi_region_kind::reserved;
            }
        }
    } // namespace

    memory_map_status validate_memory_map(const void*        buffer,
                                          unsigned long long buffer_size,
                                          unsigned long long map_size,
                                          unsigned long long descriptor_size,
                                          memory_map&        result) {
        result = {};

        // Echo the firmware's numbers so a caller can report what it refused.
        result.size   = map_size;
        result.stride = descriptor_size;

        if (map_size == 0)
            return memory_map_status::empty;

        if (descriptor_size < sizeof(efi::memory_descriptor))
            return memory_map_status::descriptor_too_small;

        // GetMemoryMap() cannot report more than the buffer it filled, and it
        // reports a whole number of descriptors: MapSize is a multiple of
        // DescriptorSize.  Deriving the count by division keeps
        // entry_count * stride <= map_size without ever multiplying.
        if (buffer == nullptr || map_size > buffer_size ||
            map_size % descriptor_size != 0)
            return memory_map_status::size_inconsistent;

        result.base        = static_cast<const unsigned char*>(buffer);
        result.entry_count = map_size / descriptor_size;

        return memory_map_status::ok;
    }

    const efi::memory_descriptor* descriptor_at(const memory_map&  map,
                                                unsigned long long index) {
        return reinterpret_cast<const efi::memory_descriptor*>(map.base +
                                                               index * map.stride);
    }

    bool build_regions(const memory_map& map, region_list& list) {
        list.count = 0;

        for (unsigned long long index = 0; index < map.entry_count; ++index) {
            const efi::memory_descriptor* descriptor = descriptor_at(map, index);

            if (descriptor->page_count > ~0ull / page_bytes)
                return false;

            const unsigned long long bytes = descriptor->page_count * page_bytes;

            if (descriptor->physical_start + bytes < descriptor->physical_start)
                return false;

            if (!list.add(descriptor->physical_start, bytes, classify(descriptor->type)))
                return false;
        }

        return true;
    }
} // namespace astia::uki
