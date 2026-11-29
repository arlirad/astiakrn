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
    using status = unsigned long long;
    using handle = void*;
    using char16 = char16_t;
    using uintn  = unsigned long long;

    inline constexpr status success = 0;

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
        void*                        boot_services;
        uintn                        number_of_table_entries;
        void*                        configuration_table;
    };

    static_assert(sizeof(table_header) == 24);
    static_assert(__builtin_offsetof(system_table, con_out) == 64);
    static_assert(__builtin_offsetof(system_table, boot_services) == 96);
    static_assert(__builtin_offsetof(system_table, configuration_table) == 112);
} // namespace astia::efi
