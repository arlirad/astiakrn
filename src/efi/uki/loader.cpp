// UKI loader: turn the embedded image into a running kernel.
//
// The EFI image carries the kernel ELF in .astia and the initrd in .initrd
// (added by llvm-objcopy after the link).  The loader copies the kernel's
// PT_LOAD segments to their physical addresses, describes firmware state in
// astia::boot::efi_handoff, leaves boot services and jumps to the kernel's
// EFI entry with a pointer to that structure.

#include "loader.hpp"

#include <astia/boot/efi_handoff.hpp>

#include "serial.hpp"

namespace efi  = astia::efi;
namespace boot = astia::boot;

namespace astia::uki {
    namespace {
        using u8  = unsigned char;
        using u16 = unsigned short;
        using u32 = unsigned int;
        using u64 = unsigned long long;

        constexpr u64 page_bytes          = 4096;
        constexpr u64 handoff_max_address = 0x3fffffffull; // stay under 1 GiB
        constexpr u64 handoff_pages       = 2;
        constexpr u32 elf_program_load    = 1;
        constexpr u16 elf_machine_x86_64  = 62;
        constexpr u16 pe_section_header   = 40;
        constexpr u32 pe_magic            = 0x00004550;
        constexpr u16 mz_magic            = 0x5a4d;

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

        struct region_list {
            boot::efi_memory_region entries[boot::efi_handoff_max_regions]{};
            unsigned int            count = 0;

            bool add(u64 base, u64 size, boot::efi_region_kind kind) {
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

        template <typename value_type>
        value_type load(const u8* bytes) {
            value_type value{};

            __builtin_memcpy(&value, bytes, sizeof(value));

            return value;
        }

        bool name_matches(const char* name, const char* expected) {
            for (unsigned int i = 0; i < 8; ++i) {
                if (name[i] != expected[i])
                    return false;

                if (expected[i] == '\0')
                    return true;
            }

            return false;
        }

        /// Locate a PE section in the loaded image and return its bytes.
        const void* find_section(const void* image, const char* name, u64& size) {
            const auto* bytes = static_cast<const u8*>(image);

            if (load<u16>(bytes) != mz_magic)
                return nullptr;

            const u32 pe_offset = load<u32>(bytes + 0x3c);

            const auto* pe = bytes + pe_offset;

            if (load<u32>(pe) != pe_magic)
                return nullptr;

            const u16 section_count = load<u16>(pe + 6);
            const u16 optional_size = load<u16>(pe + 20);

            const auto* table = pe + 24 + optional_size;

            for (u16 i = 0; i < section_count; ++i) {
                const auto* header = table + static_cast<u32>(i) * pe_section_header;

                if (!name_matches(reinterpret_cast<const char*>(header), name))
                    continue;

                const u32 virtual_size = load<u32>(header + 8);
                const u32 address      = load<u32>(header + 12);
                const u32 raw_size     = load<u32>(header + 16);

                size = virtual_size != 0 ? virtual_size : raw_size;

                return bytes + address;
            }

            return nullptr;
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

        boot::efi_region_kind classify(u32 type) {
            switch (static_cast<efi::memory_type>(type)) {
            case efi::memory_type::conventional:
            case efi::memory_type::loader_code:
            case efi::memory_type::loader_data:
            case efi::memory_type::boot_services_code:
            case efi::memory_type::boot_services_data:
                return boot::efi_region_kind::usable;
            case efi::memory_type::acpi_reclaim:
            case efi::memory_type::acpi_nvs:
                return boot::efi_region_kind::acpi;
            case efi::memory_type::mmio:
            case efi::memory_type::mmio_port_space:
                return boot::efi_region_kind::mmio;
            default:
                return boot::efi_region_kind::reserved;
            }
        }

        bool build_regions(const efi::memory_descriptor* descriptors, efi::uintn size,
                           efi::uintn descriptor_size, region_list& list) {
            list.count = 0;

            const auto* base = reinterpret_cast<const u8*>(descriptors);

            for (u64 offset = 0; offset + descriptor_size <= size;
                 offset += descriptor_size) {
                const auto* descriptor =
                    reinterpret_cast<const efi::memory_descriptor*>(base + offset);

                if (!list.add(descriptor->physical_start,
                              descriptor->page_count * page_bytes,
                              classify(descriptor->type)))
                    return false;
            }

            return true;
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

            if (system_table->boot_services->handle_protocol(
                    image, &efi::loaded_image_guid, &interface) != efi::success ||
                interface == nullptr)
                return;

            const auto* loaded =
                static_cast<const efi::loaded_image_protocol*>(interface);

            probe.image_base = reinterpret_cast<u64>(loaded->image_base);
            probe.image_size = loaded->image_size;
            probe.have_image = true;
        }

        void probe_configuration(efi::system_table* system_table, probe_result& probe) {
            for (efi::uintn i = 0; i < system_table->number_of_table_entries; ++i) {
                const efi::configuration_table& entry =
                    system_table->configuration_table[i];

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

            if (system_table->boot_services->locate_protocol(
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

        void report(const probe_result& probe, const efi::memory_descriptor* descriptors,
                    efi::uintn size, efi::uintn descriptor_size) {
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

            u64 descriptor_count = 0;
            u64 usable_bytes     = 0;

            if (descriptor_size != 0) {
                const auto* base = reinterpret_cast<const u8*>(descriptors);

                for (u64 offset = 0; offset + descriptor_size <= size;
                     offset += descriptor_size) {
                    const auto* descriptor =
                        reinterpret_cast<const efi::memory_descriptor*>(base + offset);

                    ++descriptor_count;

                    if (classify(descriptor->type) == boot::efi_region_kind::usable)
                        usable_bytes += descriptor->page_count * page_bytes;
                }
            }

            serial_write("UKI: memory descriptors=");
            serial_write_dec(descriptor_count);
            serial_write(" usable=");
            serial_write_dec(usable_bytes >> 20);
            serial_write(" MiB\r\n");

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

                if (system_table->boot_services->get_memory_map(&size, descriptors, &key,
                                                                &descriptor_size,
                                                                &version) != efi::success)
                    return false;

                if (!build_regions(descriptors, size, descriptor_size, staged_regions))
                    return false;

                if (!carve_initrd(staged_regions, final_regions, initrd_base,
                                  initrd_size))
                    return false;

                fill_handoff(handoff, final_regions, probe, initrd_base, initrd_size);

                if (system_table->boot_services->exit_boot_services(image, key) ==
                    efi::success)
                    return true;
            }

            return false;
        }
    } // namespace

    bool boot_kernel(efi::handle image, efi::system_table* system_table) {
        if (system_table == nullptr || system_table->boot_services == nullptr) {
            serial_write("UKI: boot services unavailable\r\n");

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
            system_table->boot_services->get_memory_map(
                &size, descriptors, &key, &descriptor_size, &version) == efi::success;

        report(probe, descriptors, have_map ? size : 0, descriptor_size);

        if (!probe.have_image) {
            serial_write("UKI: no loaded image\r\n");

            return false;
        }

        const auto* base = reinterpret_cast<const void*>(probe.image_base);

        u64 kernel_size = 0;
        u64 initrd_size = 0;

        const void* kernel = find_section(base, ".astia", kernel_size);
        const void* initrd = find_section(base, ".initrd", initrd_size);

        if (kernel == nullptr || initrd == nullptr) {
            serial_write("UKI: image lacks .astia or .initrd\r\n");

            return false;
        }

        serial_write("UKI: kernel bytes=");
        serial_write_hex(kernel_size);
        serial_write(" initrd bytes=");
        serial_write_hex(initrd_size);
        serial_write("\r\n");

        if (!have_map ||
            !build_regions(descriptors, size, descriptor_size, staged_regions)) {
            serial_write("UKI: memory map unavailable\r\n");

            return false;
        }

        u64 entry = 0;

        if (!load_kernel(kernel, kernel_size, staged_regions, entry)) {
            serial_write("UKI: kernel ELF is not loadable\r\n");

            return false;
        }

        efi::physical_address handoff_address = handoff_max_address;

        if (system_table->boot_services->allocate_pages(
                efi::allocate_max_address, efi::loader_data, handoff_pages,
                &handoff_address) != efi::success) {
            serial_write("UKI: handoff allocation failed\r\n");

            return false;
        }

        auto* handoff = reinterpret_cast<boot::efi_handoff*>(handoff_address);

        __builtin_memset(handoff, 0, sizeof(*handoff));

        const u64 initrd_base = reinterpret_cast<u64>(initrd);

        if (!leave_boot_services(image, system_table, handoff, probe, initrd_base,
                                 initrd_size)) {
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
