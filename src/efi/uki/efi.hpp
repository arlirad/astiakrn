#pragma once

// Minimal UEFI definitions for the Astia UKI stub.
//
// The stub is a standalone PE32+ EFI application, so it cannot use the
// kernel headers: it runs against firmware services with the Microsoft x64
// ABI, not against the kernel's freestanding runtime.  Carrying the handful
// of definitions we need here keeps the build free of an EDK2/GNU-EFI
// dependency.  Layouts follow the UEFI 2.10 specification; the asserts at
// the end pin the offsets the stub reads.

namespace astia::efi {
    using status           = unsigned long long;
    using handle           = void*;
    using char16           = char16_t;
    using uintn            = unsigned long long;
    using physical_address = unsigned long long;
    using virtual_address  = unsigned long long;

    inline constexpr status success          = 0;
    inline constexpr status buffer_too_small = 0x8000000000000005ull;
    inline constexpr status load_error       = 0x8000000000000001ull;

    /// AllocatePages: place the range at or below *address.
    inline constexpr unsigned int allocate_max_address = 1;
    /// EFI_MEMORY_TYPE used for the handoff page.
    inline constexpr unsigned int loader_data = 2;

    struct guid {
        unsigned int   data1;
        unsigned short data2;
        unsigned short data3;
        unsigned char  data4[8];
    };

    inline constexpr guid acpi_2_table_guid{
        0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
    inline constexpr guid graphics_output_guid{
        0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
    inline constexpr guid loaded_image_guid{
        0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

    /// Types as reported by GetMemoryMap.  Values are part of the ABI.
    enum class memory_type : unsigned int {
        reserved = 0,
        loader_code,
        loader_data,
        boot_services_code,
        boot_services_data,
        runtime_services_code,
        runtime_services_data,
        conventional,
        unusable,
        acpi_reclaim,
        acpi_nvs,
        mmio,
        mmio_port_space,
        pal_code,
        persistent,
    };

    struct table_header {
        unsigned long long signature;
        unsigned int       revision;
        unsigned int       header_size;
        unsigned int       crc32;
        unsigned int       reserved;
    };

    struct simple_text_output_mode {
        int  max_mode;
        int  mode;
        int  attribute;
        int  cursor_column;
        int  cursor_row;
        bool cursor_visible;
    };

    struct simple_text_output_protocol {
        status (*reset)(simple_text_output_protocol*, bool);
        status (*output_string)(simple_text_output_protocol*, const char16*);
        status (*test_string)(simple_text_output_protocol*, const char16*);
        status (*query_mode)(simple_text_output_protocol*, uintn, uintn*, uintn*);
        status (*set_mode)(simple_text_output_protocol*, uintn);
        status (*set_attribute)(simple_text_output_protocol*, uintn);
        status (*clear_screen)(simple_text_output_protocol*);
        status (*set_cursor_position)(simple_text_output_protocol*, uintn, uintn);
        status (*enable_cursor)(simple_text_output_protocol*, bool);
        simple_text_output_mode* mode;
    };

    struct memory_descriptor {
        unsigned int       type;
        physical_address   physical_start;
        virtual_address    virtual_start;
        unsigned long long page_count;
        unsigned long long attributes;
    };

    struct configuration_table {
        guid  vendor_guid;
        void* vendor_table;
    };

    struct boot_services;

    struct system_table {
        table_header                 header;
        char16*                      firmware_vendor;
        unsigned int                 firmware_revision;
        handle                       console_in_handle;
        void*                        con_in;
        handle                       console_out_handle;
        simple_text_output_protocol* con_out;
        handle                       standard_error_handle;
        simple_text_output_protocol* std_err;
        void*                        runtime_services;
        boot_services*               boot_services;
        uintn                        number_of_table_entries;
        configuration_table*         configuration_table;
    };

    struct boot_services {
        table_header header;
        void*        raise_tpl;
        void*        restore_tpl;
        status (*allocate_pages)(unsigned int, unsigned int, uintn, physical_address*);
        void* free_pages;
        status (*get_memory_map)(uintn*, memory_descriptor*, uintn*, uintn*,
                                 unsigned int*);
        void* allocate_pool;
        void* free_pool;
        void* create_event;
        void* set_timer;
        void* wait_for_event;
        void* signal_event;
        void* close_event;
        void* check_event;
        void* install_protocol_interface;
        void* reinstall_protocol_interface;
        void* uninstall_protocol_interface;
        status (*handle_protocol)(handle, const guid*, void**);
        void* reserved;
        void* register_protocol_notify;
        void* locate_handle;
        void* locate_device_path;
        void* install_configuration_table;
        void* load_image;
        void* start_image;
        void* exit;
        void* unload_image;
        status (*exit_boot_services)(handle, uintn);
        void* get_next_monotonic_count;
        void* stall;
        void* set_watchdog_timer;
        void* connect_controller;
        void* disconnect_controller;
        void* open_protocol;
        void* close_protocol;
        void* open_protocol_information;
        void* protocols_per_handle;
        void* locate_handle_buffer;
        status (*locate_protocol)(const guid*, void*, void**);
    };

    struct loaded_image_protocol {
        unsigned int       revision;
        handle             parent_handle;
        system_table*      system_table;
        handle             device_handle;
        void*              file_path;
        void*              reserved;
        unsigned int       load_options_size;
        void*              load_options;
        void*              image_base;
        unsigned long long image_size;
        unsigned int       image_code_type;
        unsigned int       image_data_type;
        void*              unload;
    };

    struct pixel_bitmask {
        unsigned int red;
        unsigned int green;
        unsigned int blue;
        unsigned int reserved;
    };

    struct graphics_output_mode_information {
        unsigned int  version;
        unsigned int  horizontal_resolution;
        unsigned int  vertical_resolution;
        unsigned int  pixel_format;
        pixel_bitmask pixel_information;
        unsigned int  pixels_per_scan_line;
    };

    struct graphics_output_mode {
        unsigned int                      max_mode;
        unsigned int                      mode;
        graphics_output_mode_information* info;
        uintn                             size_of_info;
        physical_address                  frame_buffer_base;
        uintn                             frame_buffer_size;
    };

    struct graphics_output_protocol {
        void*                 query_mode;
        void*                 set_mode;
        void*                 blt;
        graphics_output_mode* mode;
    };

    static_assert(sizeof(table_header) == 24);
    static_assert(sizeof(memory_descriptor) == 40);
    static_assert(__builtin_offsetof(system_table, con_out) == 64);
    static_assert(__builtin_offsetof(system_table, boot_services) == 96);
    static_assert(__builtin_offsetof(system_table, configuration_table) == 112);
    static_assert(__builtin_offsetof(boot_services, get_memory_map) == 56);
    static_assert(__builtin_offsetof(boot_services, handle_protocol) == 152);
    static_assert(__builtin_offsetof(boot_services, exit_boot_services) == 232);
    static_assert(__builtin_offsetof(boot_services, locate_protocol) == 320);
    static_assert(__builtin_offsetof(loaded_image_protocol, image_base) == 64);
    static_assert(__builtin_offsetof(loaded_image_protocol, image_size) == 72);
    static_assert(__builtin_offsetof(configuration_table, vendor_table) == 16);
    static_assert(__builtin_offsetof(graphics_output_protocol, mode) == 24);
    static_assert(__builtin_offsetof(graphics_output_mode, frame_buffer_base) == 24);
    static_assert(__builtin_offsetof(graphics_output_mode, frame_buffer_size) == 32);
    static_assert(__builtin_offsetof(graphics_output_mode_information,
                                     pixels_per_scan_line) == 32);
} // namespace astia::efi
