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
        constexpr u64 aperture_limit   = 0x20000000ull;

        // Gen9 plane register layout for pipes A-C, planes 1-3.
        constexpr u32 pipe_bases[]       = {0x70000, 0x71000, 0x72000};
        constexpr u32 pipe_conf_offset   = 0x08;
        constexpr u32 plane_first_offset = 0x180;
        constexpr u32 plane_stride_delta = 0x08;
        constexpr u32 plane_surf_delta   = 0x1C;
        constexpr u32 plane_offset_delta = 0x24;
        constexpr u32 plane_live_delta   = 0x2C;
        constexpr u32 planes_per_pipe    = 3;
        constexpr u32 plane_window_base  = 0x70000;
        constexpr u32 plane_window_bytes = 0x3000;
        constexpr u32 plane_enable       = 1ull << 31;
        constexpr u32 plane_tiling_mask  = 7u << 10;

        volatile u32* g_scanout_register        = nullptr;
        volatile u32* g_scanout_offset_register = nullptr;
        u64           g_scanout_base            = 0;
        u32           g_scanout_pitch           = 0;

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

        /// Locate the enabled linear plane whose surface lives in our
        /// aperture. The register mapping is moved into `out` so the surface
        /// pointer stays valid for the framebuffer's lifetime.
        bool locate_scanout(u64 gttmmio, u64 aperture, u64 aperture_base, usz pitch,
                            u64& scanout_base, framebuffer_writeback& out) {
            auto regs =
                hw::mmio_mapping::map(gttmmio + plane_window_base, plane_window_bytes);
            if (!regs) {
                astia::log::warning("fb: plane registers unavailable");

                return false;
            }

            auto* window = static_cast<volatile u32*>(regs.value.base());

            u32 dsl_before[3]{};
            u32 dsl_after[3]{};

            for (u32 index = 0; index < 3; ++index) {
                dsl_before[index] = window[(pipe_bases[index] - plane_window_base) / 4];
            }

            for (u32 spin = 0; spin < 200000; ++spin) {
                asm volatile("pause" ::: "memory");
            }

            for (u32 index = 0; index < 3; ++index) {
                dsl_after[index] = window[(pipe_bases[index] - plane_window_base) / 4];
            }

            astia::log::info("fb: dsl a=%u/%u b=%u/%u c=%u/%u", dsl_before[0],
                             dsl_after[0], dsl_before[1], dsl_after[1], dsl_before[2],
                             dsl_after[2]);

            const u32 expected_stride = pitch >= 64 ? static_cast<u32>(pitch / 64) : 0;

            bool candidate_valid = false;
            u32  candidate_pipe  = 0;
            u32  candidate_plane = 0;
            u32  candidate_local = 0;
            u32  candidate_ctl   = 0;

            for (const u32 pipe : pipe_bases) {
                const u32 local_pipe = pipe - plane_window_base;
                const u32 conf       = window[(local_pipe + pipe_conf_offset) / 4];

                astia::log::info("fb: pipe %x conf=%x", pipe, conf);

                for (u32 plane = 0; plane < planes_per_pipe; ++plane) {
                    const u32 ctl_offset = pipe + plane_first_offset + plane * 0x100;
                    const u32 local      = ctl_offset - plane_window_base;

                    const u32 ctl     = window[local / 4];
                    const u32 stride  = window[(local + plane_stride_delta) / 4];
                    const u32 address = window[(local + plane_surf_delta) / 4];
                    const u32 live    = window[(local + plane_live_delta) / 4];

                    const u64 physical = address & pte_address_mask;

                    astia::log::info(
                        "fb: p%x plane%u ctl=%x stride=%u surf=%llx live=%llx", pipe,
                        plane + 1, ctl, stride, static_cast<unsigned long long>(physical),
                        static_cast<unsigned long long>(live & pte_address_mask));

                    if (!candidate_valid && (ctl & plane_tiling_mask) == 0 &&
                        (ctl & 0x0F000000u) != 0 && stride == expected_stride) {
                        candidate_valid = true;
                        candidate_pipe  = pipe;
                        candidate_plane = plane + 1;
                        candidate_local = local;
                        candidate_ctl   = ctl;
                    }

                    if ((ctl & plane_enable) == 0 || (ctl & plane_tiling_mask) != 0)
                        continue;

                    if (physical < aperture || physical >= aperture_base + aperture_limit)
                        continue;

                    if (physical != aperture)
                        astia::log::info(
                            "fb: p%x plane%u offset=%llx", pipe, plane + 1,
                            static_cast<unsigned long long>(physical - aperture));

                    g_scanout_register        = window + (local + plane_surf_delta) / 4;
                    g_scanout_offset_register = window + (local + plane_offset_delta) / 4;
                    g_scanout_base            = physical;
                    g_scanout_pitch           = static_cast<u32>(pitch);

                    *g_scanout_offset_register = 0;

                    out.scanout_register = g_scanout_register;
                    out.scanout_mapping  = static_cast<hw::mmio_mapping&&>(regs.value);

                    scanout_base = physical;

                    astia::log::info("fb: scanout pipe=%x plane=%u surf=%llx reg=%x",
                                     pipe, plane + 1,
                                     static_cast<unsigned long long>(physical),
                                     local + plane_surf_delta);

                    return true;
                }
            }

            if (candidate_valid) {
                auto* surf = window + (candidate_local + plane_surf_delta) / 4;
                auto* live = window + (candidate_local + plane_live_delta) / 4;

                *surf = static_cast<u32>(aperture);

                asm volatile("mfence" ::: "memory");

                u32 seen_live = 0;

                for (u32 spin = 0; spin < 4000000; ++spin) {
                    seen_live = *live & static_cast<u32>(pte_address_mask);

                    if (seen_live == static_cast<u32>(aperture))
                        break;

                    asm volatile("pause" ::: "memory");
                }

                const u32 seen_surf = *surf & static_cast<u32>(pte_address_mask);

                astia::log::info(
                    "fb: probe p%x plane%u want=%llx read=%llx live=%llx ctl=%x",
                    candidate_pipe, candidate_plane,
                    static_cast<unsigned long long>(aperture),
                    static_cast<unsigned long long>(seen_surf),
                    static_cast<unsigned long long>(seen_live), candidate_ctl);

                if (seen_live == static_cast<u32>(aperture)) {
                    g_scanout_register = surf;
                    g_scanout_offset_register =
                        window + (candidate_local + plane_offset_delta) / 4;
                    g_scanout_base  = aperture;
                    g_scanout_pitch = static_cast<u32>(pitch);

                    *g_scanout_offset_register = 0;

                    out.scanout_register = g_scanout_register;
                    out.scanout_mapping  = static_cast<hw::mmio_mapping&&>(regs.value);

                    scanout_base = aperture;

                    astia::log::info("fb: scanout adopted from probe");

                    return true;
                }
            }

            astia::log::warning("fb: no enabled linear plane in aperture");

            return false;
        }
    } // namespace

    bool framebuffer_scanout_available() {
        return g_scanout_register != nullptr;
    }

    bool set_framebuffer_scanout(usz offset) {
        if (g_scanout_register == nullptr || offset >= aperture_limit)
            return false;

        // A linear primary surface must stay 256 KiB aligned on Gen9, so a
        // byte offset inside the ring is expressed through PLANE_OFFSET
        // (source Y in pixels) and the surface base stays put.
        if (g_scanout_offset_register != nullptr && g_scanout_pitch != 0) {
            if (offset % g_scanout_pitch != 0 || offset / g_scanout_pitch > 0xFFFF)
                return false;

            const u32 y = static_cast<u32>(offset / g_scanout_pitch);

            *g_scanout_offset_register = y << 16;

            asm volatile("mfence" ::: "memory");

            *g_scanout_register = static_cast<u32>(g_scanout_base);

            asm volatile("mfence" ::: "memory");

            return true;
        }

        *g_scanout_register = static_cast<u32>(g_scanout_base + offset);

        asm volatile("mfence" ::: "memory");

        return true;
    }

    bool map_framebuffer_writeback(u64 aperture, usz visible_size, u32 ring_rows,
                                   usz row_bytes, usz pitch, framebuffer_writeback& out) {
        if (aperture == 0 || visible_size == 0)
            return false;

        pci_bdf vga{};

        if (!find_vga(vga))
            return false;

        u32 identity = 0;

        if (!hw::pci_config_read32(vga, 0, identity) || (identity & 0xFFFF) != 0x8086)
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

        if (aperture - aperture_base >= aperture_limit)
            return false;

        astia::log::info(
            "fb: diag gtt=%llx apbase=%llx ap=%llx vis=%llu ring=%u row=%llu",
            static_cast<unsigned long long>(gttmmio),
            static_cast<unsigned long long>(aperture_base),
            static_cast<unsigned long long>(aperture),
            static_cast<unsigned long long>(visible_size), ring_rows,
            static_cast<unsigned long long>(row_bytes));

        const usz visible_pages = (visible_size + page_bytes - 1) / page_bytes;

        if (visible_pages == 0 || visible_pages > 0x40000)
            return false;

        usz ring_pages    = 0;
        usz frame_pages   = visible_pages;
        usz mapping_bytes = visible_size;

        u64        scanout_base = aperture;
        const bool scanout =
            locate_scanout(gttmmio, aperture, aperture_base, pitch, scanout_base, out);

        const u64 scanout_delta = scanout_base - aperture_base;

        if (scanout && ring_rows > 0 && row_bytes != 0 && row_bytes % page_bytes == 0) {
            const u64 ring_bytes = static_cast<u64>(ring_rows) * row_bytes;

            if (ring_bytes / row_bytes == ring_rows &&
                ring_bytes <= aperture_limit - scanout_delta &&
                ring_bytes <= static_cast<u64>(~usz{0})) {
                const usz pages = static_cast<usz>(ring_bytes) / page_bytes;

                if (pages != 0 && pages <= 0x40000) {
                    ring_pages    = pages;
                    frame_pages   = pages;
                    mapping_bytes = static_cast<usz>(ring_bytes);
                }
            }
        }

        // The aperture view extends past the ring so that a scan starting
        // near the end still has a full visible window; those extra entries
        // wrap back to the ring start.
        const usz mapped_pages =
            ring_pages == 0 ? visible_pages : ring_pages + visible_pages;

        if (mapped_pages > 0x40000 || scanout_delta / page_bytes + mapped_pages > 0x20000)
            return false;

        const u64 frame = mm::kernel_frames().alloc(frame_pages);

        if (frame == mm::frame_allocator::invalid_frame)
            return false;

        asm volatile("wbinvd" ::: "memory");

        auto wc = hw::mmio_mapping::map_write_combining(frame, mapping_bytes);
        if (!wc) {
            mm::kernel_frames().release(frame, frame_pages);

            return false;
        }

        auto gtt = hw::mmio_mapping::map(gttmmio + 0x800000, mapped_pages * 8);
        if (!gtt) {
            mm::kernel_frames().release(frame, frame_pages);

            return false;
        }

        // Black the backing store before the display can see it through the
        // new PTEs; otherwise a stale ring shows up until the renderer clears.
        auto* bytes = static_cast<volatile u8*>(wc.value.base());

        usz offset = 0;

        for (; offset + sizeof(u64) <= mapping_bytes; offset += sizeof(u64)) {
            *reinterpret_cast<volatile u64*>(bytes + offset) = 0;
        }

        for (; offset < mapping_bytes; ++offset) {
            bytes[offset] = 0;
        }

        asm volatile("sfence" ::: "memory");

        auto* ptes = static_cast<volatile u64*>(gtt.value.base());

        const u64 first = scanout_delta / page_bytes;

        for (usz index = 0; index < mapped_pages; ++index) {
            const usz source = ring_pages == 0 ? index : index % ring_pages;

            ptes[first + index] =
                ((frame + static_cast<u64>(source) * page_bytes) & pte_address_mask) |
                pte_present;
        }

        asm volatile("mfence" ::: "memory");

        out.pixels    = wc.value.base();
        out.physical  = frame;
        out.size      = mapping_bytes;
        out.mapping   = static_cast<hw::mmio_mapping&&>(wc.value);
        out.ring_rows = ring_pages == 0 ? 0 : ring_rows;
        out.row_bytes = row_bytes;

        astia::log::info("fb: writeback frame=%llx pages=%llu aperture=%llx ring=%u",
                         static_cast<unsigned long long>(frame),
                         static_cast<unsigned long long>(frame_pages),
                         static_cast<unsigned long long>(aperture), out.ring_rows);

        return true;
    }
} // namespace astia::arch
