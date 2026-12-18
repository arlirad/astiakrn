#include "pci_config.hpp"

#include <astia/arch/pci_config.hpp>

// PCI configuration space through an ECAM (Enhanced Configuration Access
// Mechanism) window, as described by the device tree `pci-host-ecam-generic`
// binding and the PCI Express base specification.  One 4 KiB config page per
// function: bus << 20 | device << 15 | function << 12.
//
// QEMU's `virt` machine places the ECAM inside the identity-mapped device
// window [kernel_window_base, RAM), so config space is plain device MMIO.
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

        u64 mmio_base   = 0;
        u64 mmio_size   = 0;
        u64 mmio_cursor = 0;

        [[nodiscard]] u64 config_offset(pci_bdf address, u16 offset) {
            return (static_cast<u64>(address.bus - ecam_bus_first) << bus_shift) |
                   (static_cast<u64>(address.device) << device_shift) |
                   (static_cast<u64>(address.function) << function_shift) |
                   (offset & 0xffcu);
        }

        [[nodiscard]] bool valid_access(pci_bdf address, u16 offset) {
            if (!ecam_ready || !address.valid() || address.bus < ecam_bus_first ||
                address.bus > ecam_bus_last || offset > 0xffcu)
                return false;

            const u64 position = config_offset(address, offset);

            return position <= ecam_size && ecam_size - position >= 4;
        }

        [[nodiscard]] volatile u8* config_pointer(pci_bdf address, u16 offset) {
            return reinterpret_cast<volatile u8*>(ecam_base +
                                                  config_offset(address, offset));
        }
    } // namespace

    namespace armv7 {
        void set_pci_ecam(u64 base, u64 size, u8 bus_start, u8 bus_end) {
            ecam_base      = base;
            ecam_size      = size;
            ecam_bus_first = bus_start;
            ecam_bus_last  = bus_end;
            ecam_ready     = size != 0 && bus_start <= bus_end;
        }

        void set_pci_mmio_window(u64 base, u64 size) {
            mmio_base   = base;
            mmio_size   = size;
            mmio_cursor = base;
        }

        bool assign_pci_bar(u64 size, u64& address) {
            if (size == 0 || (size & (size - 1)) != 0 || mmio_base == 0 ||
                mmio_size == 0)
                return false;

            const u64 aligned = (mmio_cursor + size - 1) & ~(size - 1);

            if (aligned < mmio_cursor || aligned < mmio_base ||
                aligned - mmio_base > mmio_size ||
                size > mmio_size - (aligned - mmio_base))
                return false;

            mmio_cursor = aligned + size;
            address     = aligned;

            return true;
        }
    } // namespace armv7

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (!valid_access(address, offset) || (offset & 3u) != 0)
            return ~u32{0};

        return *reinterpret_cast<volatile const u32*>(config_pointer(address, offset));
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!valid_access(address, offset) || (offset & 3u) != 0)
            return;

        *reinterpret_cast<volatile u32*>(config_pointer(address, offset)) = value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        if (!valid_access(address, offset))
            return;

        config_pointer(address, offset)[offset & 3u] = value;
    }
} // namespace astia::arch
