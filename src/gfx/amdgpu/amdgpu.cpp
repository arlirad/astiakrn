#include <astia/hw/pci.hpp>
#include <astia/log.hpp>

#include "internal.hpp"

using logs = astia::log::context<"gfx">::child<"amdgpu">;

/*
 * AMD display bring-up, in small steps.
 *
 * This first step only identifies the device and its BARs.  It deliberately
 * touches no MMIO and returns no device: the firmware framebuffer keeps the
 * display running while the register programming is developed and verified.
 * A wrong MMIO write to a GPU can hang the whole machine, so writes are only
 * added once they are understood.
 */

namespace astia::gfx::detail {
    namespace {
        constexpr u16 amd_vendor         = 0x1002;
        constexpr u8  display_base_class = 0x03;
        constexpr u16 config_absent_id   = 0xffff;

        struct amd_device {
            hw::pci_bdf bdf{};
            u16         vendor = 0;
            u16         device = 0;
        };

        bool read_identity(hw::pci_bdf address, amd_device& out) {
            u32 identity = 0;

            if (!hw::pci_config_read32(address, 0x00, identity) ||
                (identity & 0xffff) == config_absent_id)
                return false;

            if ((identity & 0xffff) != amd_vendor)
                return false;

            u32 class_value = 0;

            if (!hw::pci_config_read32(address, 0x08, class_value))
                return false;

            if (((class_value >> 24) & 0xff) != display_base_class)
                return false;

            out.bdf    = address;
            out.vendor = static_cast<u16>(identity & 0xffff);
            out.device = static_cast<u16>(identity >> 16);

            return true;
        }

        bool find_amd_display(amd_device& out) {
            for (u16 bus = 0; bus < 256; ++bus) {
                for (u8 device = 0; device < 32; ++device) {
                    for (u8 function = 0; function < 8; ++function) {
                        const hw::pci_bdf address{static_cast<u8>(bus), device, function};

                        if (read_identity(address, out))
                            return true;
                    }
                }
            }

            return false;
        }

        u64 memory_bar(u32 low, u32 high) {
            if ((low & 0x1u) != 0)
                return low & 0xfffffffcull;

            return (low & 0xfffffff0ull) | (static_cast<u64>(high) << 32);
        }
    } // namespace

    device* probe_amdgpu(const boot::framebuffer_info& info) {
        if (!info.valid())
            return nullptr;

        amd_device gpu;

        if (!find_amd_display(gpu))
            return nullptr;

        u32 bar0_low  = 0;
        u32 bar0_high = 0;
        u32 bar2_low  = 0;
        u32 bar2_high = 0;
        u32 bar5      = 0;

        (void) hw::pci_config_read32(gpu.bdf, 0x10, bar0_low);
        (void) hw::pci_config_read32(gpu.bdf, 0x14, bar0_high);
        (void) hw::pci_config_read32(gpu.bdf, 0x18, bar2_low);
        (void) hw::pci_config_read32(gpu.bdf, 0x1c, bar2_high);
        (void) hw::pci_config_read32(gpu.bdf, 0x24, bar5);

        logs::info("found %04x:%04x at %02x:%02x.%u mmio=%llx vram=%llx doorbell=%llx",
                   gpu.vendor, gpu.device, gpu.bdf.bus, gpu.bdf.device, gpu.bdf.function,
                   static_cast<unsigned long long>(memory_bar(bar0_low, bar0_high)),
                   static_cast<unsigned long long>(memory_bar(bar2_low, bar2_high)),
                   static_cast<unsigned long long>(bar5 & 0xfffffff0u));

        return nullptr;
    }
} // namespace astia::gfx::detail
