#include "pci_config.hpp"

#include <astia/arch/pci_config.hpp>

// PCI configuration space through an ECAM (Enhanced Configuration Access
// Mechanism) window, as described by the device tree `pci-host-ecam-generic`
// binding and the PCI Express base specification.  One 4 KiB config page per
// function: bus << 20 | device << 15 | function << 12.
//
// QEMU's `virt` machine places the ECAM inside the identity-mapped device
// window [kernel_window_base, RAM), so config space is plain device MMIO.
// The windows themselves are validated against RAM and each other by the
// device-tree parser before they are published here.
namespace astia::arch {
    namespace {
        constexpr u64 bus_shift      = 20;
        constexpr u64 device_shift   = 15;
        constexpr u64 function_shift = 12;

        u64  ecam_base      = 0;
        u64  ecam_size      = 0;
        u8   ecam_bus_first = 0;
        u8   ecam_bus_last  = 0;
        bool ecam_ready     = false;

        u64 mmio_base = 0;
        u64 mmio_size = 0;

        [[nodiscard]] u64 config_offset(pci_bdf address, u16 offset) {
            return (static_cast<u64>(address.bus - ecam_bus_first) << bus_shift) |
                   (static_cast<u64>(address.device) << device_shift) |
                   (static_cast<u64>(address.function) << function_shift) |
                   (offset & 0xffcu);
        }

        /// `width` is 4 for dword accesses and 1 for raw byte accesses: the
        /// last three bytes of a function's page are reachable byte-wise even
        /// though a dword read there would cross into the next function.
        [[nodiscard]] bool valid_access(pci_bdf address, u16 offset, u32 width) {
            if (!ecam_ready || !address.valid() || address.bus < ecam_bus_first ||
                address.bus > ecam_bus_last || offset > 0xfffu)
                return false;

            if (width == 4 && (offset & 3u) != 0)
                return false;

            const u64 position = config_offset(address, offset);

            return position <= ecam_size && ecam_size - position >= width;
        }

        [[nodiscard]] volatile u8* config_pointer(pci_bdf address, u16 offset) {
            return reinterpret_cast<volatile u8*>(ecam_base +
                                                  config_offset(address, offset));
        }

        /// Half-open extent intersection; an overflowing extent is treated as
        /// a conflict so callers reject it.
        [[nodiscard]] bool overlaps(u64 first, u64 first_size, u64 second,
                                    u64 second_size) {
            if (first_size == 0 || second_size == 0)
                return false;

            if (first > ~u64{0} - first_size || second > ~u64{0} - second_size)
                return true;

            return first < second ? second - first < first_size
                                  : first - second < second_size;
        }
    } // namespace

    namespace armv7 {
        void set_pci_ecam(u64 base, u64 size, u8 bus_start, u8 bus_end) {
            ecam_base      = base;
            ecam_size      = size;
            ecam_bus_first = bus_start;
            ecam_bus_last  = bus_end;

            const u64 buses =
                bus_start <= bus_end ? static_cast<u64>(bus_end) - bus_start + 1 : 0;

            // One 4 KiB page per function and one 1 MiB page per bus: an
            // unaligned or undersized window would alias functions.
            ecam_ready = buses != 0 && size != 0 && (base & 0xfffull) == 0 &&
                         base <= ~u64{0} - size && size >= (buses << bus_shift);
        }

        void set_pci_mmio_window(u64 base, u64 size) {
            mmio_base = base;
            mmio_size = size;
        }

        /// A BAR may only live inside the parsed 32-bit MMIO window and must
        /// not alias the ECAM: both are identity-mapped device memory, so an
        /// address in the wrong window would drive the wrong hardware.
        bool pci_bar_window_valid(u64 base, u64 size) {
            if (size == 0 || mmio_base == 0 || mmio_size == 0 || base < mmio_base ||
                base - mmio_base > mmio_size || size > mmio_size - (base - mmio_base))
                return false;

            return !overlaps(base, size, ecam_base, ecam_size);
        }
    } // namespace armv7

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (!valid_access(address, offset, 4))
            return ~u32{0};

        return *reinterpret_cast<volatile const u32*>(config_pointer(address, offset));
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!valid_access(address, offset, 4))
            return;

        *reinterpret_cast<volatile u32*>(config_pointer(address, offset)) = value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        if (!valid_access(address, offset, 1))
            return;

        config_pointer(address, offset)[offset & 3u] = value;
    }
} // namespace astia::arch
