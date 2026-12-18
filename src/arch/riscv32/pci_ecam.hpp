#pragma once

#include <astia/arch/pci_config.hpp>
#include <astia/common.hpp>

// PCIe ECAM window geometry, shared by the port's config-space accessors and
// their host test: one 4 KiB config page per function, bus << 20 |
// device << 15 | function << 12.
namespace astia::arch::riscv32 {
    /// The ECAM window published by the boot stage.  Only the buses covered by
    /// `size` are reachable; bus 0 alone is mapped on `virt`.
    struct ecam_window {
        u64 base      = 0;
        u64 size      = 0;
        u8  bus_first = 0;
        u8  bus_last  = 0;

        /// A ready window is page aligned, large enough for its buses and
        /// does not wrap.
        constexpr bool ready() const {
            const u64 buses =
                bus_first <= bus_last ? static_cast<u64>(bus_last) - bus_first + 1 : 0;

            return buses != 0 && size != 0 && (base & 0xfffull) == 0 &&
                   base <= ~u64{0} - size && size >= (buses << 20);
        }
    };

    /// Returned by ecam_offset() for an out-of-bounds access.
    inline constexpr u64 invalid_offset = ~u64{0};

    /// Byte offset of a configuration access inside `window`, or
    /// `invalid_offset`.  `width` is 4 for dword accesses and 1 for raw byte
    /// accesses: the last three bytes of a function's page stay reachable
    /// byte-wise even though a dword read there would cross into the next
    /// function.
    constexpr u64 ecam_offset(const ecam_window& window, pci_bdf address, u16 offset,
                              u32 width) {
        if (!window.ready() || !address.valid() || address.bus < window.bus_first ||
            address.bus > window.bus_last || offset > 0xfffu)
            return invalid_offset;

        if (width == 4 && (offset & 3u) != 0)
            return invalid_offset;

        const u64 position = (static_cast<u64>(address.bus - window.bus_first) << 20) |
                             (static_cast<u64>(address.device) << 15) |
                             (static_cast<u64>(address.function) << 12) |
                             (offset & 0xffcu);

        if (position > window.size || window.size - position < width)
            return invalid_offset;

        return position;
    }
} // namespace astia::arch::riscv32
