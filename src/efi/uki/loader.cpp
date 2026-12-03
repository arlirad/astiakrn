// UKI loader: turn the embedded image into a running kernel.
//
// The EFI image carries the kernel ELF in .astia and the initrd in .initrd
// (added by llvm-objcopy after the link).  The loader copies the kernel's
// PT_LOAD segments to their physical addresses, describes firmware state in
// astia::boot::efi_handoff, leaves boot services and jumps to the kernel's
// EFI entry with a pointer to that structure.

#include "loader.hpp"

#include <astia/boot/efi_handoff.hpp>

#include "memory_map.hpp"
#include "pe.hpp"
#include "serial.hpp"

namespace efi  = astia::efi;
namespace boot = astia::boot;

namespace astia::uki {
    namespace {
        using u8  = unsigned char;
        using u16 = unsigned short;
        using u32 = unsigned int;
        using u64 = unsigned long long;

        constexpr u64 handoff_max_address    = 0x3fffffffull; // stay under 1 GiB
        constexpr u64 handoff_pages          = 2;
        constexpr u32 elf_program_load       = 1;
        constexpr u16 elf_machine_x86_64     = 62;
        constexpr u64 system_table_signature = 0x5453595320494249ull; // "IBI SYST"

        // Firmware publishes a handful of configuration tables; real machines
        // report fewer than twenty.  The array's length is only the firmware
        // count, so cap the scan instead of reading whatever it claims.
        constexpr efi::uintn configuration_table_limit = 64;

        struct probe_result {
            u64  image_base       = 0;
            u64  image_size       = 0;
            u64  rsdp             = 0;
            u64  frame_buffer     = 0;
            u32  width            = 0;
            u32  height           = 0;
            u32  pitch            = 0;
            u32  pixel_format     = 0;
            bool have_image       = false;
            bool have_framebuffer = false;
        };

        struct elf64_header {
            u8  ident[16];
            u16 type;
            u16 machine;
            u32 version;
            u64 entry;
            u64 program_offset;
            u64 section_offset;
            u32 flags;
            u16 header_size;
            u16 program_entry_size;
            u16 program_count;
            u16 section_entry_size;
            u16 section_count;
            u16 section_names;
        };

        struct elf64_program_header {
            u32 type;
            u32 flags;
            u64 offset;
            u64 virtual_address;
            u64 physical_address;
            u64 file_size;
            u64 memory_size;
            u64 align;
        };

        // File-scope so the loader never needs a multi-kilobyte stack frame:
        // the Microsoft x64 ABI would ask for __chkstk past one page.
        region_list staged_regions;
        region_list final_regions;

        /// True when every byte of [base, base + size) is in a usable region.
        /// The list is not sorted (the initrd carve appends), so scan it.
        bool range_is_usable(const region_list& list, u64 base, u64 size) {
            const u64 end = base + size;

            for (u64 cursor = base; cursor < end;) {
                u64 next = cursor;

                for (unsigned int i = 0; i < list.count; ++i) {
                    const boot::efi_memory_region& region = list.entries[i];

                    if (region.kind != boot::efi_region_kind::usable)
                        continue;

                    if (cursor < region.base || cursor >= region.base + region.size)
                        continue;

                    next = region.base + region.size;

                    break;
                }

                if (next == cursor)
                    return false;

                cursor = next;
            }

            return true;
        }

        bool load_kernel(const void* image, u64 size, const region_list& usable,
                         u64& entry) {
            if (size < sizeof(elf64_header))
                return false;

            const auto* bytes = static_cast<const u8*>(image);

            elf64_header header{};

            __builtin_memcpy(&header, bytes, sizeof(header));

            if (header.ident[0] != 0x7f || header.ident[1] != 'E' ||
                header.ident[2] != 'L' || header.ident[3] != 'F')
                return false;

            if (header.ident[4] != 2 || header.machine != elf_machine_x86_64 ||
                header.program_entry_size != sizeof(elf64_program_header) ||
                header.program_count == 0)
                return false;

            const u64 table_bytes =
                static_cast<u64>(header.program_count) * header.program_entry_size;

            if (header.program_offset > size ||
                table_bytes > size - header.program_offset)
                return false;

            const auto* table = bytes + header.program_offset;

            entry = 0;

            for (u16 i = 0; i < header.program_count; ++i) {
                elf64_program_header program{};

                __builtin_memcpy(&program,
                                 table + static_cast<u64>(i) * header.program_entry_size,
                                 sizeof(program));

                if (program.type != elf_program_load)
                    continue;

                if (program.offset > size || program.file_size > size - program.offset ||
                    program.memory_size < program.file_size)
                    return false;

                // The kernel is linked at fixed physical addresses, so it
                // cannot be relocated.  Refuse to overwrite memory firmware
                // still owns instead of corrupting a real machine.
                if (!range_is_usable(usable, program.physical_address,
                                     program.memory_size)) {
                    serial_write("UKI: segment paddr=");
                    serial_write_hex(program.physical_address);
                    serial_write(" size=");
                    serial_write_hex(program.memory_size);
                    serial_write("\r\n");

                    return false;
                }

                __builtin_memcpy(reinterpret_cast<void*>(program.physical_address),
                                 bytes + program.offset, program.file_size);

                if (program.memory_size > program.file_size)
                    __builtin_memset(reinterpret_cast<void*>(program.physical_address +
                                                             program.file_size),
                                     0, program.memory_size - program.file_size);

                if (header.entry >= program.virtual_address &&
                    header.entry - program.virtual_address < program.memory_size)
                    entry = program.physical_address +
                            (header.entry - program.virtual_address);
            }

            return entry != 0;
        }

        /// Usable regions that contain the initrd are split so the kernel
        /// never hands the initrd's pages to the frame allocator.
        bool carve_initrd(const region_list& source, region_list& target, u64 base,
                          u64 size) {
            target.count = 0;

            if (size == 0)
                return true;

            const u64 end = base + size;

            for (unsigned int i = 0; i < source.count; ++i) {
                const boot::efi_memory_region& region = source.entries[i];

                const u64 region_end = region.base + region.size;

                if (region.kind != boot::efi_region_kind::usable || region_end <= base ||
                    region.base >= end) {
                    if (!target.add(region.base, region.size, region.kind))
                        return false;

                    continue;
                }

                if (region.base < base &&
                    !target.add(region.base, base - region.base, region.kind))
                    return false;

                if (region_end > end && !target.add(end, region_end - end, region.kind))
                    return false;
            }

            return target.add(base, size, boot::efi_region_kind::reserved);
        }

        void fill_handoff(boot::efi_handoff* handoff, const region_list& regions,
                          const probe_result& probe, u64 initrd_base, u64 initrd_size) {
            handoff->magic        = boot::efi_handoff_magic;
            handoff->version      = boot::efi_handoff_version;
            handoff->region_count = regions.count;
            handoff->rsdp         = probe.rsdp;
            handoff->frame_buffer = probe.have_framebuffer ? probe.frame_buffer : 0;
            handoff->width        = probe.have_framebuffer ? probe.width : 0;
            handoff->height       = probe.have_framebuffer ? probe.height : 0;
            handoff->pitch        = probe.have_framebuffer ? probe.pitch : 0;
            handoff->pixel_format = probe.have_framebuffer ? probe.pixel_format : 0;
            handoff->initrd_base  = initrd_base;
            handoff->initrd_size  = initrd_size;

            for (unsigned int i = 0; i < regions.count; ++i) {
                handoff->regions[i] = regions.entries[i];
            }
        }

        void probe_loaded_image(efi::handle image, efi::system_table* system_table,
                                probe_result& probe) {
            void* interface = nullptr;

            if (system_table->services->handle_protocol(image, &efi::loaded_image_guid,
                                                        &interface) != efi::success ||
                interface == nullptr)
                return;

            const auto* loaded =
                static_cast<const efi::loaded_image_protocol*>(interface);

            probe.image_base = reinterpret_cast<u64>(loaded->image_base);
            probe.image_size = loaded->image_size;
            probe.have_image = true;
        }

        void probe_configuration(efi::system_table* system_table, probe_result& probe) {
            if (system_table->config_tables == nullptr)
                return;

            if (system_table->number_of_table_entries > configuration_table_limit) {
                serial_write("UKI: configuration table count=");
                serial_write_dec(system_table->number_of_table_entries);
                serial_write(" exceeds limit, ACPI ignored\r\n");

                return;
            }

            for (efi::uintn i = 0; i < system_table->number_of_table_entries; ++i) {
                const efi::configuration_table& entry = system_table->config_tables[i];

                if (entry.vendor_guid.data1 != efi::acpi_2_table_guid.data1 ||
                    entry.vendor_guid.data2 != efi::acpi_2_table_guid.data2 ||
                    entry.vendor_guid.data3 != efi::acpi_2_table_guid.data3)
                    continue;

                probe.rsdp = reinterpret_cast<u64>(entry.vendor_table);

                break;
            }
        }

        void probe_framebuffer(efi::system_table* system_table, probe_result& probe) {
            void* interface = nullptr;

            if (system_table->services->locate_protocol(
                    &efi::graphics_output_guid, nullptr, &interface) != efi::success ||
                interface == nullptr)
                return;

            const auto* gop =
                static_cast<const efi::graphics_output_protocol*>(interface);

            if (gop->mode == nullptr || gop->mode->info == nullptr)
                return;

            // Normalise GOP's pixel format to the kernel's two 32-bit
            // layouts: 0 = RGBX8888, 1 = BGRX8888.  Bitmask modes are
            // accepted when their channel masks match one of them; BLT-only
            // and exotic masks leave the framebuffer absent.
            u32 format = gop->mode->info->pixel_format;
            if (format == 2) {
                const auto& mask = gop->mode->info->pixel_information;

                if (mask.red == 0x00ff0000 && mask.green == 0x0000ff00 &&
                    mask.blue == 0x000000ff)
                    format = 1;
                else if (mask.red == 0x000000ff && mask.green == 0x0000ff00 &&
                         mask.blue == 0x00ff0000)
                    format = 0;
                else
                    return;
            }

            if (format != 0 && format != 1)
                return;

            probe.frame_buffer = gop->mode->frame_buffer_base;
            probe.width        = gop->mode->info->horizontal_resolution;
            probe.height       = gop->mode->info->vertical_resolution;
            // GOP reports the stride in pixels; the kernel contract is bytes.
            probe.pitch            = gop->mode->info->pixels_per_scan_line * 4;
            probe.pixel_format     = format;
            probe.have_framebuffer = true;
        }

        void report_memory_map(memory_map_status status, const memory_map& map,
                               const region_list* regions) {
            serial_write("UKI: memory descriptors=");

            if (status == memory_map_status::ok) {
                u64 usable_bytes = 0;

                if (regions != nullptr) {
                    for (unsigned int i = 0; i < regions->count; ++i) {
                        if (regions->entries[i].kind == boot::efi_region_kind::usable)
                            usable_bytes += regions->entries[i].size;
                    }
                }

                serial_write_dec(map.entry_count);
                serial_write(" usable=");
                serial_write_dec(usable_bytes >> 20);
                serial_write(" MiB\r\n");

                return;
            }

            serial_write("0 rejected: ");

            switch (status) {
            case memory_map_status::empty:
                serial_write("empty map");
                break;
            case memory_map_status::descriptor_too_small:
                serial_write("descriptor size=");
                serial_write_dec(map.stride);
                break;
            case memory_map_status::size_inconsistent:
                serial_write("map size=");
                serial_write_dec(map.size);
                break;
            case memory_map_status::ok:
                break;
            }

            serial_write("\r\n");
        }

        void report(const probe_result& probe, memory_map_status status,
                    const memory_map& map, const region_list* regions) {
            serial_write("UKI: image ");

            if (probe.have_image) {
                serial_write("base=");
                serial_write_hex(probe.image_base);
                serial_write(" size=");
                serial_write_hex(probe.image_size);
            }
            else {
                serial_write("absent");
            }

            serial_write("\r\n");

            report_memory_map(status, map, regions);

            serial_write("UKI: rsdp=");

            if (probe.rsdp != 0)
                serial_write_hex(probe.rsdp);
            else
                serial_write("absent");

            serial_write("\r\n");

            serial_write("UKI: framebuffer=");

            if (probe.have_framebuffer) {
                serial_write_hex(probe.frame_buffer);
                serial_write(" ");
                serial_write_dec(probe.width);
                serial_write("x");
                serial_write_dec(probe.height);
                serial_write(" pitch=");
                serial_write_dec(probe.pitch);
            }
            else {
                serial_write("absent");
            }

            serial_write("\r\n");
        }

        bool leave_boot_services(efi::handle image, efi::system_table* system_table,
                                 boot::efi_handoff* handoff, const probe_result& probe,
                                 u64 initrd_base, u64 initrd_size) {
            static efi::memory_descriptor descriptors[512];

            for (unsigned int attempt = 0; attempt < 4; ++attempt) {
                efi::uintn size            = sizeof(descriptors);
                efi::uintn key             = 0;
                efi::uintn descriptor_size = 0;

                unsigned int version = 0;

                if (system_table->services->get_memory_map(&size, descriptors, &key,
                                                           &descriptor_size,
                                                           &version) != efi::success)
                    return false;

                memory_map map;

                if (validate_memory_map(descriptors, sizeof(descriptors), size,
                                        descriptor_size, map) != memory_map_status::ok) {
                    serial_write("UKI: refreshed memory map rejected\r\n");

                    return false;
                }

                if (!build_regions(map, staged_regions))
                    return false;

                if (!carve_initrd(staged_regions, final_regions, initrd_base,
                                  initrd_size))
                    return false;

                fill_handoff(handoff, final_regions, probe, initrd_base, initrd_size);

                if (system_table->services->exit_boot_services(image, key) ==
                    efi::success)
                    return true;
            }

            return false;
        }
    } // namespace

    bool boot_kernel(efi::handle image, efi::system_table* system_table) {
        if (system_table == nullptr || system_table->services == nullptr) {
            serial_write("UKI: boot services unavailable\r\n");

            return false;
        }

        if (system_table->header.signature != system_table_signature) {
            serial_write("UKI: invalid system table\r\n");

            return false;
        }

        probe_result probe;

        probe_loaded_image(image, system_table, probe);
        probe_configuration(system_table, probe);
        probe_framebuffer(system_table, probe);

        // One map for the report and one for the handoff would let the two
        // disagree; the report uses the same descriptors the handoff will.
        static efi::memory_descriptor descriptors[512];

        efi::uintn size            = sizeof(descriptors);
        efi::uintn key             = 0;
        efi::uintn descriptor_size = 0;

        unsigned int version = 0;

        const bool have_map =
            system_table->services->get_memory_map(
                &size, descriptors, &key, &descriptor_size, &version) == efi::success;

        if (!have_map)
            serial_write("UKI: get_memory_map failed\r\n");

        memory_map        map;
        memory_map_status map_status = validate_memory_map(
            descriptors, sizeof(descriptors), have_map ? size : 0, descriptor_size, map);

        const bool regions_ok =
            map_status == memory_map_status::ok && build_regions(map, staged_regions);

        report(probe, map_status, map, regions_ok ? &staged_regions : nullptr);

        if (!probe.have_image) {
            serial_write("UKI: no loaded image\r\n");

            return false;
        }

        const auto* base = reinterpret_cast<const void*>(probe.image_base);

        pe_image parsed;

        if (!validate_pe_image(base, probe.image_size, parsed)) {
            serial_write("UKI: malformed PE image\r\n");

            return false;
        }

        pe_section kernel;
        pe_section initrd;

        if (!find_pe_section(parsed, ".astia", kernel) ||
            !find_pe_section(parsed, ".initrd", initrd)) {
            serial_write("UKI: image lacks .astia or .initrd\r\n");

            return false;
        }

        serial_write("UKI: kernel bytes=");
        serial_write_hex(kernel.size);
        serial_write(" initrd bytes=");
        serial_write_hex(initrd.size);
        serial_write("\r\n");

        if (!regions_ok) {
            serial_write("UKI: memory map unavailable\r\n");

            return false;
        }

        u64 entry = 0;

        if (!load_kernel(kernel.data, kernel.size, staged_regions, entry)) {
            serial_write("UKI: kernel ELF is not loadable\r\n");

            return false;
        }

        efi::physical_address handoff_address = handoff_max_address;

        if (system_table->services->allocate_pages(efi::allocate_max_address,
                                                   efi::loader_data, handoff_pages,
                                                   &handoff_address) != efi::success) {
            serial_write("UKI: handoff allocation failed\r\n");

            return false;
        }

        auto* handoff = reinterpret_cast<boot::efi_handoff*>(handoff_address);

        __builtin_memset(handoff, 0, sizeof(*handoff));

        const u64 initrd_base = reinterpret_cast<u64>(initrd.data);

        if (!leave_boot_services(image, system_table, handoff, probe, initrd_base,
                                 initrd.size)) {
            serial_write("UKI: exit boot services failed\r\n");

            return false;
        }

        serial_write("UKI: boot services left, jumping entry=");
        serial_write_hex(entry);
        serial_write("\r\n");

        using entry_fn = void (*)(void*);

        reinterpret_cast<entry_fn>(entry)(handoff);

        while (true) {
            __asm__ volatile("hlt");
        }
    }
} // namespace astia::uki
