#include <astia/arch/framebuffer.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame_allocator.hpp>

namespace astia::arch {
    namespace {
        constexpr u64 pte_address_mask = 0x000FFFFFFFFFF000ull;
        constexpr u64 pte_present      = 1ull;
        constexpr usz page_bytes       = 4096;

        bool find_vga(pci_bdf& vga) {
            vga = pci_bdf{0, 2, 0};

            u32 id = 0;

            if (hw::pci_config_read32(vga, 0, id) && (id & 0xFFFF) != 0xFFFF) {
                u32 cls = 0;

                if (hw::pci_config_read32(vga, 0x08, cls) && ((cls >> 24) & 0xFF) == 0x03)
                    return true;
            }

            for (u8 device = 0; device < 32; ++device) {
                for (u8 function = 0; function < 8; ++function) {
                    pci_bdf address{0, device, function};

                    u32 vendor = 0;

                    if (!hw::pci_config_read32(address, 0, vendor) ||
                        (vendor & 0xFFFF) == 0xFFFF)
                        continue;

                    u32 cls = 0;

                    if (!hw::pci_config_read32(address, 0x08, cls) ||
                        ((cls >> 24) & 0xFF) != 0x03)
                        continue;

                    vga = address;

                    return true;
                }
            }

            return false;
        }
    } // namespace

    bool map_framebuffer_writeback(u64 aperture, usz size, framebuffer_writeback& out) {
        if (aperture == 0 || size == 0)
            return false;

        pci_bdf vga{};

        if (!find_vga(vga))
            return false;

        u32 bar0 = 0;
        u32 bar1 = 0;
        u32 bar2 = 0;
        u32 bar3 = 0;

        (void) hw::pci_config_read32(vga, 0x10, bar0);
        (void) hw::pci_config_read32(vga, 0x14, bar1);
        (void) hw::pci_config_read32(vga, 0x18, bar2);
        (void) hw::pci_config_read32(vga, 0x1C, bar3);

        const u64 gttmmio =
            (bar0 & 0xFFFFFFF0ull) | (static_cast<u64>(bar1 & 0xFFFFFFFFu) << 32);
        const u64 aperture_base =
            (bar2 & 0xFFFFFFF0ull) | (static_cast<u64>(bar3 & 0xFFFFFFFFu) << 32);

        if ((bar0 & 1u) != 0 || gttmmio == 0 || aperture < aperture_base)
            return false;

        const usz pages = (size + page_bytes - 1) / page_bytes;

        if (pages == 0 || pages > 0x40000)
            return false;

        const u64 frame = mm::kernel_frames().alloc(pages);

        if (frame == mm::frame_allocator::invalid_frame)
            return false;

        asm volatile("wbinvd" ::: "memory");

        auto wc = hw::mmio_mapping::map_write_combining(frame, size);
        if (!wc) {
            mm::kernel_frames().release(frame, pages);

            return false;
        }

        auto gtt = hw::mmio_mapping::map(gttmmio + 0x800000, pages * 8);
        if (!gtt) {
            mm::kernel_frames().release(frame, pages);

            return false;
        }

        auto* ptes = static_cast<volatile u64*>(gtt.value.base());

        const u64 first = (aperture - aperture_base) / page_bytes;

        for (usz index = 0; index < pages; ++index) {
            ptes[first + index] =
                ((frame + static_cast<u64>(index) * page_bytes) & pte_address_mask) |
                pte_present;
        }

        asm volatile("mfence" ::: "memory");

        out.pixels   = wc.value.base();
        out.physical = frame;
        out.size     = size;
        out.mapping  = static_cast<hw::mmio_mapping&&>(wc.value);

        astia::log::info("fb: writeback frame=%llx pages=%llu aperture=%llx",
                         static_cast<unsigned long long>(frame),
                         static_cast<unsigned long long>(pages),
                         static_cast<unsigned long long>(aperture));

        return true;
    }
} // namespace astia::arch
