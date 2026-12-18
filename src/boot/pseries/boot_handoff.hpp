#pragma once

#include <astia/boot.hpp>

#include "fdt.hpp"

namespace astia::boot::pseries {
    /// Platform information collected by generic_boot from SLOF.
    boot_info& platform_information();

    /// Published generic boot_info consumed by the boot_info init step.
    astia::boot::boot_info& published_boot_info();

    /// Translate the pseries view into the generic boot_info: usable memory,
    /// reserved kernel/DTB ranges, cmdline, initrd and rsdp=0 (no ACPI).
    bool fill_boot_info(const boot_info& parsed, astia::boot::boot_info& out);
} // namespace astia::boot::pseries
