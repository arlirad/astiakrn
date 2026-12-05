#pragma once

#include <astia/acpi.hpp>

#include "tables.hpp"

namespace astia::acpi::detail {
    /// Parse the ACPI HPET table: base address, minimum tick, revision and
    /// page protection.  The event timer block id is kept for diagnostics;
    /// the live capabilities are read from the mapped HPET window.
    bool parse_hpet(const table& source, hpet_info& out);
} // namespace astia::acpi::detail
