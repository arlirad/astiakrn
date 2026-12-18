#include <astia/arch/pci_config.hpp>

// The sun4m SS-5 has no PCI host bridge: all devices sit on SBus or the
// on-board I/O bus.  Configuration reads therefore report the absent-device
// value and writes have nowhere to go.
namespace astia::arch {
    u32 pci_config_read32(pci_bdf address, u16 offset) {
        (void) address;
        (void) offset;

        return ~u32{0};
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        (void) address;
        (void) offset;
        (void) value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        (void) address;
        (void) offset;
        (void) value;
    }
} // namespace astia::arch
