#include "mcfg.hpp"

namespace astia::acpi::detail {
    namespace {
        constexpr usz mcfg_header_reserved_offset = 36;
        constexpr usz mcfg_header_reserved_length = 8;
        constexpr usz mcfg_entry_reserved_offset  = 12;
        constexpr usz mcfg_entry_reserved_length  = 4;

        u8 checksum(const u8* bytes, usz length) {
            u8 sum = 0;

            for (usz index = 0; index < length; ++index) {
                sum = static_cast<u8>(sum + bytes[index]);
            }

            return sum;
        }

        bool reserved_zero(const u8* bytes, usz length) {
            for (usz index = 0; index < length; ++index) {
                if (bytes[index] != 0)
                    return false;
            }

            return true;
        }

        bool overlap(u64 first, u64 size, u64 other_first, u64 other_size) {
            return first < other_first ? other_first - first < size
                                       : first - other_first < other_size;
        }

        bool bus_ranges_overlap(const hw::pci_ecam_window& left,
                                const hw::pci_ecam_window& right) {
            return left.segment == right.segment && left.start_bus <= right.end_bus &&
                   right.start_bus <= left.end_bus;
        }

        mcfg_error status_error(hw::pci_ecam_window_status status) {
            switch (status) {
            case hw::pci_ecam_window_status::bad_bus_range:
                return mcfg_error::bad_bus_range;
            case hw::pci_ecam_window_status::misaligned_base:
                return mcfg_error::misaligned_base;
            case hw::pci_ecam_window_status::address_overflow:
                return mcfg_error::address_overflow;
            case hw::pci_ecam_window_status::ok:
                return mcfg_error::none;
            }

            return mcfg_error::bad_length;
        }
    } // namespace

    bool parse_mcfg(const table& source, mcfg_table& out) {
        out = {};

        const u8* bytes = source.bytes.data();

        const usz size = source.bytes.size();

        if (bytes == nullptr || size < sdt_header_size) {
            out.error = mcfg_error::bad_length;

            return false;
        }

        if (load_u32(bytes) != mcfg_signature) {
            out.error = mcfg_error::bad_signature;

            return false;
        }

        const u32 length = load_u32(bytes + 4);

        if (length < mcfg_header_length || length > size || length > max_table_bytes ||
            (length - mcfg_header_length) % mcfg_entry_length != 0) {
            out.error = mcfg_error::bad_length;

            return false;
        }

        if (bytes[8] != mcfg_revision) {
            out.error = mcfg_error::bad_revision;

            return false;
        }

        if (checksum(bytes, length) != 0) {
            out.error = mcfg_error::bad_checksum;

            return false;
        }

        if (!reserved_zero(bytes + mcfg_header_reserved_offset,
                           mcfg_header_reserved_length)) {
            out.error = mcfg_error::reserved_nonzero;

            return false;
        }

        const usz entry_count = (length - mcfg_header_length) / mcfg_entry_length;
        if (entry_count == 0) {
            out.error = mcfg_error::bad_length;

            return false;
        }

        if (entry_count > hw::pci_ecam_max_windows) {
            out.error = mcfg_error::too_many;

            return false;
        }

        for (usz index = 0; index < entry_count; ++index) {
            const u8* entry = bytes + mcfg_header_length + index * mcfg_entry_length;

            if (!reserved_zero(entry + mcfg_entry_reserved_offset,
                               mcfg_entry_reserved_length)) {
                out.error = mcfg_error::reserved_nonzero;

                return false;
            }

            const hw::pci_ecam_window window{
                load_u64(entry),
                load_u16(entry + 8),
                entry[10],
                entry[11],
            };

            u64 first       = 0;
            u64 window_size = 0;

            const hw::pci_ecam_window_status status =
                hw::pci_ecam_resolve(window, first, window_size);

            if (status != hw::pci_ecam_window_status::ok) {
                out.error = status_error(status);

                return false;
            }

            for (usz prior = 0; prior < index; ++prior) {
                const hw::pci_ecam_window& other = out.windows[prior];

                u64 other_first = 0;
                u64 other_size  = 0;

                (void) hw::pci_ecam_resolve(other, other_first, other_size);

                if (bus_ranges_overlap(window, other)) {
                    out.error = (window.start_bus == other.start_bus &&
                                 window.end_bus == other.end_bus)
                                    ? mcfg_error::duplicate
                                    : mcfg_error::overlap;

                    return false;
                }

                if (overlap(first, window_size, other_first, other_size)) {
                    out.error = mcfg_error::overlap;

                    return false;
                }
            }

            out.windows[out.count++] = window;
        }

        return true;
    }

    const char* mcfg_error_text(mcfg_error error) {
        switch (error) {
        case mcfg_error::none:
            return "ok";
        case mcfg_error::bad_signature:
            return "signature";
        case mcfg_error::bad_revision:
            return "revision";
        case mcfg_error::bad_length:
            return "length";
        case mcfg_error::bad_checksum:
            return "checksum";
        case mcfg_error::reserved_nonzero:
            return "reserved fields";
        case mcfg_error::bad_bus_range:
            return "bus range";
        case mcfg_error::misaligned_base:
            return "base alignment";
        case mcfg_error::address_overflow:
            return "address overflow";
        case mcfg_error::duplicate:
            return "duplicate window";
        case mcfg_error::overlap:
            return "overlapping window";
        case mcfg_error::too_many:
            return "window count";
        }

        return "unknown";
    }
} // namespace astia::acpi::detail
