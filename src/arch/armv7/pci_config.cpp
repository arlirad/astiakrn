#include <astia/arch/pci_config.hpp>
#include <astia/common.hpp>

namespace astia::arch {
    // No PCI host driver on the ARMv7 port yet: configuration space reads
    // return the "no device" value and writes are ignored.
    u32 pci_config_read32(pci_bdf, u16) {
        return 0xffffffffu;
    }

    void pci_config_write32(pci_bdf, u16, u32) {}
} // namespace astia::arch
