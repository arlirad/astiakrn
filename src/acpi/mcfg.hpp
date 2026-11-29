#pragma once

#include <astia/hw/pci_ecam.hpp>

#include "tables.hpp"

namespace astia::acpi::detail {
    inline constexpr u32 mcfg_signature     = signature("MCFG");
    inline constexpr usz mcfg_header_length = 44;
    inline constexpr usz mcfg_entry_length  = 16;
    inline constexpr u32 mcfg_revision      = 1;

    enum class mcfg_error : u8 {
        none,
        bad_signature,
        bad_revision,
        bad_length,
        bad_checksum,
        reserved_nonzero,
        bad_bus_range,
        misaligned_base,
        address_overflow,
        duplicate,
        overlap,
        too_many,
    };

    const char* mcfg_error_text(mcfg_error error);

    struct mcfg_table {
        hw::pci_ecam_window windows[hw::pci_ecam_max_windows]{};
        usz                 count = 0;
        mcfg_error          error = mcfg_error::none;
    };

    /// Validate one MCFG table and decode its allocation structures. The
    /// whole table is rejected on the first malformed, duplicate, or
    /// overlapping entry.
    bool parse_mcfg(const table& source, mcfg_table& out);
} // namespace astia::acpi::detail
