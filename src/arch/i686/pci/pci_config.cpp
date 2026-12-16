#include <astia/arch/pci_config.hpp>

#include "io.hpp"

// PCI configuration space through the legacy 0xCF8/0xCFC pair (mechanism
// #1), the classic PC chipset path.  The x86_64 port uses the same ports.

namespace astia::arch::i686 {
    namespace {
        constexpr u16 config_address = 0xCF8;
        constexpr u16 config_data    = 0xCFC;

        constexpr u32 enable_bit = 1u << 31;

        u32 address_register(pci_bdf address, u16 offset) {
            return enable_bit | (static_cast<u32>(address.bus) << 16) |
                   (static_cast<u32>(address.device) << 11) |
                   (static_cast<u32>(address.function) << 8) |
                   static_cast<u32>(offset & 0xFCu);
        }
    } // namespace
} // namespace astia::arch::i686

namespace astia::arch {
    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (!address.valid())
            return 0xFFFFFFFFu;

        i686::outl(i686::config_address,
                   i686::address_register(address, offset));

        return i686::inl(i686::config_data);
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!address.valid())
            return;

        i686::outl(i686::config_address,
                   i686::address_register(address, offset));
        i686::outl(i686::config_data, value);
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        const u32 aligned = pci_config_read32(address, offset);
        const u32 shift   = static_cast<u32>(offset & 3u) * 8u;
        const u32 mask    = ~(0xFFu << shift);

        pci_config_write32(address, offset,
                           (aligned & mask) | (static_cast<u32>(value) << shift));
    }
} // namespace astia::arch
