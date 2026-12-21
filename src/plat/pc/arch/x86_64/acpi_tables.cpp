// ACPI table access for a generic x86-64 PC.
//
// The platform has no flat firmware table blob: ACPI is discovered through
// the RSDP the bootloader hands over (the EFI configuration table, or the
// Multiboot2/PVH field), and astia::acpi walks the RSDP tree from there.
// These entry points exist because the platform interface is uniform.

#include <astia/plat/firmware.hpp>

namespace astia::plat {
    bool acpi_tables_size(u32& size) {
        (void) size;

        return false;
    }

    bool acpi_tables_read(u8* destination, u32 capacity) {
        (void) destination;
        (void) capacity;

        return false;
    }
} // namespace astia::plat
