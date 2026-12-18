#include <astia/arch/pci_config.hpp>

// PCI configuration space through the GT64120 controller on Malta.  QEMU's
// Malta bootloader moves the GT registers to physical 0x1be00000 (from
// 0x14000000) and uses the classic 0xcf8 address / 0xcfc data pair, so the
// kernel sees them at the KSEG1 addresses below.

namespace astia::arch {
    namespace {
        constexpr u64 config_address = 0xffffffffbbe00cf8ull;
        constexpr u64 config_data    = 0xffffffffbbe00cfcull;

        /// The GT64120 config address register is a little-endian register:
        /// on this big-endian bus the value must be byte-swapped.
        u32 address_value(pci_bdf address, u16 offset) {
            const u32 value = 0x80000000u | (static_cast<u32>(address.bus) << 16) |
                              (static_cast<u32>(address.device) << 11) |
                              (static_cast<u32>(address.function) << 8) |
                              (static_cast<u32>(offset) & 0xfcu);

            return ((value & 0x000000ffu) << 24) | ((value & 0x0000ff00u) << 8) |
                   ((value & 0x00ff0000u) >> 8) | ((value & 0xff000000u) >> 24);
        }

        /// The GT64120 data register is little-endian too, so the dword is
        /// byte-swapped on this big-endian bus - except for the host bridge
        /// itself (bus 0, device 0), which QEMU leaves unswapped like the
        /// hardware.
        u32 data_value(pci_bdf address, u32 value) {
            if (address.bus == 0 && address.device == 0)
                return value;

            return __builtin_bswap32(value);
        }
    } // namespace

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        *reinterpret_cast<volatile u32*>(config_address) = address_value(address, offset);

        return data_value(address, *reinterpret_cast<volatile const u32*>(config_data));
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        *reinterpret_cast<volatile u32*>(config_address) = address_value(address, offset);
        *reinterpret_cast<volatile u32*>(config_data)    = data_value(address, value);
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        // Read-modify-write the containing dword: PCI config space is
        // little-endian, so byte 0 is bits 7:0 of the returned value.
        const u32 aligned = static_cast<u32>(offset) & ~3u;
        const u32 shift   = (static_cast<u32>(offset) & 3u) * 8;
        u32       dword   = pci_config_read32(address, static_cast<u16>(aligned));

        dword = (dword & ~(0xffu << shift)) | (static_cast<u32>(value) << shift);

        pci_config_write32(address, static_cast<u16>(aligned), dword);
    }
} // namespace astia::arch
