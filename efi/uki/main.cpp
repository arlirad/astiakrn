// Astia UKI stub.
//
// The stub is loaded by firmware as a PE32+ EFI application.  It reports what
// the firmware handed over -- the loaded image, the memory map, the ACPI
// RSDP and the GOP framebuffer -- on COM1.  Loading the kernel image and
// leaving boot services come next.

#include "efi.hpp"
#include "serial.hpp"

namespace efi = astia::efi;

namespace {
    constexpr unsigned long long page_bytes = 4096;

    struct probe_result {
        unsigned long long image_base       = 0;
        unsigned long long image_size       = 0;
        unsigned long long descriptor_count = 0;
        unsigned long long usable_bytes     = 0;
        unsigned long long rsdp             = 0;
        unsigned long long frame_buffer     = 0;
        unsigned int       width            = 0;
        unsigned int       height           = 0;
        unsigned int       pitch            = 0;
        bool               have_image       = false;
        bool               have_memory_map  = false;
        bool               have_framebuffer = false;
    };

    void console_write(efi::system_table* system_table, const char* text) {
        if (system_table == nullptr || system_table->con_out == nullptr)
            return;

        constexpr unsigned int capacity = 128;

        efi::char16 line[capacity];

        unsigned int index = 0;

        for (; *text != '\0' && index + 2 < capacity; ++text) {
            line[index++] = static_cast<unsigned char>(*text) == '\n'
                                ? u'\r'
                                : static_cast<efi::char16>(*text);

            if (line[index - 1] == u'\r')
                line[index++] = u'\n';
        }

        line[index] = u'\0';

        system_table->con_out->output_string(system_table->con_out, line);
    }

    bool guid_equal(const efi::guid& lhs, const efi::guid& rhs) {
        if (lhs.data1 != rhs.data1 || lhs.data2 != rhs.data2 || lhs.data3 != rhs.data3)
            return false;

        for (unsigned int i = 0; i < sizeof(lhs.data4); ++i) {
            if (lhs.data4[i] != rhs.data4[i])
                return false;
        }

        return true;
    }

    // Memory the kernel may hand to the frame allocator once boot services
    // are gone.  Runtime services and ACPI NVS/reclaim memory stay out: the
    // firmware keeps using them after ExitBootServices.
    bool memory_is_usable(efi::memory_type type) {
        switch (type) {
        case efi::memory_type::loader_code:
        case efi::memory_type::loader_data:
        case efi::memory_type::boot_services_code:
        case efi::memory_type::boot_services_data:
        case efi::memory_type::conventional:
            return true;
        default:
            return false;
        }
    }

    void probe_image(efi::handle image, efi::system_table* system_table,
                     probe_result& result) {
        void* interface = nullptr;

        if (system_table->boot_services->handle_protocol(image, &efi::loaded_image_guid,
                                                         &interface) != efi::success ||
            interface == nullptr)
            return;

        const auto* loaded = static_cast<const efi::loaded_image_protocol*>(interface);

        result.image_base = reinterpret_cast<unsigned long long>(loaded->image_base);
        result.image_size = loaded->image_size;
        result.have_image = true;
    }

    void probe_memory_map(efi::system_table* system_table, probe_result& result) {
        static efi::memory_descriptor descriptors[512];

        efi::uintn size            = sizeof(descriptors);
        efi::uintn key             = 0;
        efi::uintn descriptor_size = 0;

        unsigned int version = 0;

        if (system_table->boot_services->get_memory_map(
                &size, descriptors, &key, &descriptor_size, &version) != efi::success ||
            descriptor_size == 0)
            return;

        const auto* base = reinterpret_cast<const unsigned char*>(descriptors);

        for (unsigned long long offset = 0; offset + descriptor_size <= size;
             offset += descriptor_size) {
            const auto* descriptor =
                reinterpret_cast<const efi::memory_descriptor*>(base + offset);

            ++result.descriptor_count;

            if (memory_is_usable(static_cast<efi::memory_type>(descriptor->type)))
                result.usable_bytes += descriptor->page_count * page_bytes;
        }

        result.have_memory_map = true;
    }

    void probe_configuration(efi::system_table* system_table, probe_result& result) {
        for (efi::uintn i = 0; i < system_table->number_of_table_entries; ++i) {
            const efi::configuration_table& entry = system_table->configuration_table[i];

            if (!guid_equal(entry.vendor_guid, efi::acpi_2_table_guid))
                continue;

            result.rsdp = reinterpret_cast<unsigned long long>(entry.vendor_table);

            break;
        }
    }

    void probe_framebuffer(efi::system_table* system_table, probe_result& result) {
        void* interface = nullptr;

        if (system_table->boot_services->locate_protocol(
                &efi::graphics_output_guid, nullptr, &interface) != efi::success ||
            interface == nullptr)
            return;

        const auto* gop = static_cast<const efi::graphics_output_protocol*>(interface);

        if (gop->mode == nullptr || gop->mode->info == nullptr)
            return;

        result.frame_buffer     = gop->mode->frame_buffer_base;
        result.width            = gop->mode->info->horizontal_resolution;
        result.height           = gop->mode->info->vertical_resolution;
        result.pitch            = gop->mode->info->pixels_per_scan_line;
        result.have_framebuffer = true;
    }

    void report(const probe_result& result) {
        using astia::uki::serial_write;
        using astia::uki::serial_write_dec;
        using astia::uki::serial_write_hex;

        serial_write("UKI: image ");

        if (result.have_image) {
            serial_write("base=");
            serial_write_hex(result.image_base);
            serial_write(" size=");
            serial_write_hex(result.image_size);
        }
        else {
            serial_write("absent");
        }

        serial_write("\r\n");

        serial_write("UKI: memory descriptors=");

        if (result.have_memory_map) {
            serial_write_dec(result.descriptor_count);
            serial_write(" usable=");
            serial_write_dec(result.usable_bytes >> 20);
            serial_write(" MiB");
        }
        else {
            serial_write("absent");
        }

        serial_write("\r\n");

        serial_write("UKI: rsdp=");

        if (result.rsdp != 0)
            serial_write_hex(result.rsdp);
        else
            serial_write("absent");

        serial_write("\r\n");

        serial_write("UKI: framebuffer=");

        if (result.have_framebuffer) {
            serial_write_hex(result.frame_buffer);
            serial_write(" ");
            serial_write_dec(result.width);
            serial_write("x");
            serial_write_dec(result.height);
            serial_write(" pitch=");
            serial_write_dec(result.pitch);
        }
        else {
            serial_write("absent");
        }

        serial_write("\r\n");
    }
} // namespace

extern "C" efi::status efi_main(efi::handle image, efi::system_table* system_table) {
    astia::uki::serial_init();
    astia::uki::serial_write("Astia UKI: EFI application entered\r\n");
    console_write(system_table, "Astia UKI: EFI application entered\n");

    probe_result result;

    if (system_table != nullptr && system_table->boot_services != nullptr) {
        probe_image(image, system_table, result);
        probe_memory_map(system_table, result);
        probe_configuration(system_table, result);
        probe_framebuffer(system_table, result);
    }

    report(result);

    return efi::success;
}
