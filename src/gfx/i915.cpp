#include <astia/hw/driver.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame_allocator.hpp>

#include "internal.hpp"

namespace astia::gfx {
    namespace {
        constexpr u64 pte_address_mask = 0x000FFFFFFFFFF000ull;
        constexpr u64 pte_present      = 1ull;
        constexpr usz page_bytes       = 4096;
        constexpr u64 aperture_limit   = 0x20000000ull;

        // Gen9 plane register layout for pipes A-C, planes 1-3.
        constexpr u32 pipe_bases[]        = {0x70000, 0x71000, 0x72000};
        constexpr u32 plane_first_offset  = 0x180;
        constexpr u32 plane_stride_delta  = 0x08;
        constexpr u32 plane_surf_delta    = 0x1C;
        constexpr u32 plane_offset_delta  = 0x24;
        constexpr u32 planes_per_pipe     = 3;
        constexpr u32 plane_window_base   = 0x70000;
        constexpr u32 plane_window_bytes  = 0x3000;
        constexpr u32 plane_enable        = 1u << 31;
        constexpr u32 plane_tiling_mask   = 7u << 10;
        constexpr u32 FORCEWAKE_MT_ENABLE = 1u << 5;

        bool find_vga(hw::pci_bdf& vga) {
            vga = hw::pci_bdf{0, 2, 0};

            u32 id = 0;

            if (hw::pci_config_read32(vga, 0, id) && (id & 0xFFFF) != 0xFFFF) {
                u32 cls = 0;

                if (hw::pci_config_read32(vga, 0x08, cls) && ((cls >> 24) & 0xFF) == 0x03)
                    return true;
            }

            for (u8 device = 0; device < 32; ++device) {
                for (u8 function = 0; function < 8; ++function) {
                    hw::pci_bdf address{0, device, function};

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

        class i915_display final : public device {
            public:
            bool initialize(const boot::framebuffer_info& info) {
                if (!info.valid())
                    return false;

                hw::pci_bdf vga{};

                if (!find_vga(vga))
                    return false;

                u32 identity = 0;

                if (!hw::pci_config_read32(vga, 0, identity) ||
                    (identity & 0xFFFF) != 0x8086)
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

                if ((bar0 & 1u) != 0 || gttmmio == 0 ||
                    info.physical_address < aperture_base)
                    return false;

                if (info.physical_address - aperture_base >= aperture_limit)
                    return false;

                _gttmmio       = gttmmio;
                _aperture_base = aperture_base;
                _aperture      = info.physical_address;
                _visible_size  = static_cast<usz>(info.pitch) * info.height;
                _pitch         = info.pitch;
                _width         = info.width;
                _height        = info.height;
                _format        = info.pixel_format;
                _scanout_base  = _aperture;

                if (_visible_size == 0)
                    return false;

                if (!locate_scanout())
                    return false;

                (void) probe_blt();

                astia::log::info("gfx: i915 gtt=%llx aperture=%llx surf=%llx ring-ready",
                                 static_cast<unsigned long long>(_gttmmio),
                                 static_cast<unsigned long long>(_aperture),
                                 static_cast<unsigned long long>(_scanout_base));

                return true;
            }

            const char* name() const override {
                return "i915-display";
            }

            optional<surface> alloc_surface(const surface_desc& desc) override {
                if (desc.width == 0 || desc.height == 0 || _pitch == 0)
                    return error_t::einval;

                const usz visible_pages = (_visible_size + page_bytes - 1) / page_bytes;

                if (visible_pages == 0 || visible_pages > 0x40000)
                    return error_t::erange;

                usz ring_pages    = 0;
                usz frame_pages   = visible_pages;
                usz mapping_bytes = _visible_size;

                if (desc.ring_rows > 0 && desc.row_bytes != 0 &&
                    desc.row_bytes % page_bytes == 0) {
                    const u64 ring_bytes =
                        static_cast<u64>(desc.ring_rows) * desc.row_bytes;
                    const u64 delta = _scanout_base - _aperture_base;

                    if (ring_bytes / desc.row_bytes == desc.ring_rows &&
                        ring_bytes <= aperture_limit - delta &&
                        ring_bytes <= static_cast<u64>(~usz{0})) {
                        const usz pages = static_cast<usz>(ring_bytes) / page_bytes;

                        if (pages != 0 && pages <= 0x40000) {
                            ring_pages    = pages;
                            frame_pages   = pages;
                            mapping_bytes = static_cast<usz>(ring_bytes);
                        }
                    }
                }

                const usz mapped_pages =
                    ring_pages == 0 ? visible_pages : ring_pages + visible_pages;
                const u64 first = (_scanout_base - _aperture_base) / page_bytes;

                if (mapped_pages > 0x40000 || first + mapped_pages > 0x20000)
                    return error_t::erange;

                record* slot = free_record();

                if (slot == nullptr)
                    return error_t::enospc;

                const u64 frame = mm::kernel_frames().alloc(frame_pages);

                if (frame == mm::frame_allocator::invalid_frame)
                    return error_t::enomem;

                asm volatile("wbinvd" ::: "memory");

                auto wc = hw::mmio_mapping::map_write_combining(frame, mapping_bytes);
                if (!wc) {
                    mm::kernel_frames().release(frame, frame_pages);

                    return error_t::enomem;
                }

                auto gtt = hw::mmio_mapping::map(_gttmmio + 0x800000, mapped_pages * 8);
                if (!gtt) {
                    mm::kernel_frames().release(frame, frame_pages);

                    return error_t::enomem;
                }

                auto* bytes = static_cast<volatile u8*>(wc.value.base());

                usz offset = 0;

                for (; offset + sizeof(u64) <= mapping_bytes; offset += sizeof(u64))
                    *reinterpret_cast<volatile u64*>(bytes + offset) = 0;

                for (; offset < mapping_bytes; ++offset)
                    bytes[offset] = 0;

                asm volatile("sfence" ::: "memory");

                auto* ptes = static_cast<volatile u64*>(gtt.value.base());

                for (usz index = 0; index < mapped_pages; ++index) {
                    const usz source = ring_pages == 0 ? index : index % ring_pages;

                    ptes[first + index] =
                        ((frame + static_cast<u64>(source) * page_bytes) &
                         pte_address_mask) |
                        pte_present;
                }

                asm volatile("mfence" ::: "memory");

                // Best-effort GGTT invalidation.  The display already follows
                // the rewritten PTEs here, but this keeps CPU and display
                // translations in sync where the register is writable.
                auto flush = hw::mmio_mapping::map(_gttmmio + 0x101008, 4);

                if (flush) {
                    auto* control = static_cast<volatile u32*>(flush.value.base());

                    *control = 1;

                    asm volatile("mfence" ::: "memory");
                }

                slot->used             = true;
                slot->handle           = allocate_handle();
                slot->frame            = frame;
                slot->pages            = frame_pages;
                slot->mapping          = static_cast<hw::mmio_mapping&&>(wc.value);
                slot->info             = surface_info{};
                slot->info.width       = desc.width;
                slot->info.height      = desc.height;
                slot->info.pitch       = _pitch;
                slot->info.ring_rows   = ring_pages == 0 ? 0 : desc.ring_rows;
                slot->info.row_bytes   = desc.row_bytes;
                slot->info.format      = desc.format;
                slot->info.physical    = frame;
                slot->info.gpu_address = _scanout_base;
                slot->info.size        = mapping_bytes;
                slot->info.pixels      = slot->mapping.base();

                astia::log::info("gfx: i915 surface %ux%u ring=%u", desc.width,
                                 desc.height, slot->info.ring_rows);

                return make_surface(slot->handle, slot->info);
            }

            bool pan(u32 handle, u32 source_y) override {
                record* slot = find_record(handle);

                if (slot == nullptr || slot->info.ring_rows == 0 ||
                    _offset_register == nullptr || source_y > 0xFFFF)
                    return false;

                *_offset_register = source_y << 16;

                asm volatile("mfence" ::: "memory");

                return true;
            }

            bool scanout(u32, u32, u32) override {
                // SURF is deliberately never rewritten: a flip there latches
                // the pre-rewrite GGTT translations on this platform.
                return false;
            }

            bool flush() override {
                asm volatile("sfence" ::: "memory");

                return true;
            }

            void release_surface(u32 handle) override {
                record* slot = find_record(handle);

                if (slot == nullptr)
                    return;

                if (slot->frame != 0)
                    mm::kernel_frames().release(slot->frame, slot->pages);

                slot->mapping = {};
                slot->info    = {};
                slot->frame   = 0;
                slot->pages   = 0;
                slot->used    = false;
                slot->handle  = 0;
            }

            private:
            struct record {
                bool             used   = false;
                u32              handle = 0;
                u64              frame  = 0;
                usz              pages  = 0;
                hw::mmio_mapping mapping{};
                surface_info     info{};
            };

            static constexpr u32 max_surfaces = 4;

            /// Wake the GT and read the BLT ring state.  BLT register
            /// accesses are forcewake-gated: touching them while the GT is
            /// asleep can hang the bus, so the ring is not programmed until
            /// both render and GT acknowledge the request.
            bool probe_blt() {
                auto gt         = hw::mmio_mapping::map(_gttmmio + 0xA000, 0x1000);
                auto render_ack = hw::mmio_mapping::map(_gttmmio + 0xD000, 0x1000);
                auto gt_ack     = hw::mmio_mapping::map(_gttmmio + 0x130000, 0x1000);

                if (!gt || !render_ack || !gt_ack) {
                    astia::log::warning("gfx: i915 blt registers unavailable");

                    return false;
                }

                auto* render_request =
                    static_cast<volatile u32*>(gt.value.base()) + 0x278 / 4;
                auto* gt_request =
                    static_cast<volatile u32*>(gt.value.base()) + 0x188 / 4;
                auto* render_ack_value =
                    static_cast<volatile u32*>(render_ack.value.base()) + 0xD84 / 4;
                auto* gt_ack_value =
                    static_cast<volatile u32*>(gt_ack.value.base()) + 0x44 / 4;

                *render_request = 1;
                *gt_request     = 1;

                asm volatile("mfence" ::: "memory");

                u32 render  = 0;
                u32 blitter = 0;

                for (u32 spin = 0; spin < 2000000; ++spin) {
                    render  = *render_ack_value;
                    blitter = *gt_ack_value;

                    if ((render & 1) != 0 && (blitter & 1) != 0)
                        break;

                    asm volatile("pause" ::: "memory");
                }

                // Gen9 needs the documented fallback toggle when the normal
                // ACK collides with a hardware wake request.
                for (u32 pass = 1;
                     pass <= 10 && ((render & 1) == 0 || (blitter & 1) == 0); ++pass) {
                    for (u32 spin = 0; spin < 200000; ++spin) {
                        render  = *render_ack_value;
                        blitter = *gt_ack_value;

                        if ((render & 0x8000) == 0 && (blitter & 0x8000) == 0)
                            break;

                        asm volatile("pause" ::: "memory");
                    }

                    *render_request |= 0x8000;
                    *gt_request |= 0x8000;

                    for (u32 spin = 0; spin < 200000; ++spin) {
                        asm volatile("pause" ::: "memory");
                    }

                    for (u32 spin = 0; spin < 200000; ++spin) {
                        render  = *render_ack_value;
                        blitter = *gt_ack_value;

                        if ((render & 0x8000) != 0 && (blitter & 0x8000) != 0)
                            break;

                        asm volatile("pause" ::: "memory");
                    }

                    *render_request &= ~0x8000u;
                    *gt_request &= ~0x8000u;
                }

                // One safe write-only retry: PW_2 request, media forcewake
                // and the MT enable bit, then only ACK reads.  Do not touch
                // the power-gated GT state registers here; they block the bus
                // while the GT is off.
                if ((render & 1) == 0 || (blitter & 1) == 0) {
                    auto  well = hw::mmio_mapping::map(_gttmmio + 0x45000, 0x1000);
                    auto* media_request =
                        static_cast<volatile u32*>(gt.value.base()) + 0xA270 / 4;
                    auto* media_ack_value =
                        static_cast<volatile u32*>(render_ack.value.base()) + 0xD88 / 4;

                    if (well)
                        static_cast<volatile u32*>(well.value.base())[0x404 / 4] |= 0x2;

                    *gt_request    = FORCEWAKE_MT_ENABLE | 1;
                    *media_request = 1;

                    asm volatile("mfence" ::: "memory");

                    u32 media = 0;

                    for (u32 spin = 0; spin < 1000000; ++spin) {
                        blitter = *gt_ack_value;
                        media   = *media_ack_value;

                        if ((blitter & 1) != 0 || (media & 1) != 0)
                            break;

                        asm volatile("pause" ::: "memory");
                    }

                    const u32 well_value =
                        well ? static_cast<volatile u32*>(well.value.base())[0x404 / 4]
                             : 0;

                    astia::log::info("gfx: i915 gt media=%x mt=%x well=%x", media,
                                     blitter, well_value);

                    *media_request = 0;
                }

                render  = *render_ack_value;
                blitter = *gt_ack_value;

                astia::log::info("gfx: i915 blt forcewake render=%x gt=%x", render,
                                 blitter);

                if ((render & 1) == 0 || (blitter & 1) == 0) {
                    *render_request = 0;
                    *gt_request     = 0;

                    asm volatile("mfence" ::: "memory");

                    return false;
                }

                auto blt = hw::mmio_mapping::map(_gttmmio + 0x22000, 0x1000);
                if (!blt) {
                    astia::log::warning("gfx: i915 blt ring unavailable");

                    *render_request = 0;
                    *gt_request     = 0;

                    return false;
                }

                auto* ring_ctl  = static_cast<volatile u32*>(blt.value.base()) + 0x3C / 4;
                auto* ring_head = static_cast<volatile u32*>(blt.value.base()) + 0x34 / 4;
                auto* ring_tail = static_cast<volatile u32*>(blt.value.base()) + 0x30 / 4;
                auto* ring_start =
                    static_cast<volatile u32*>(blt.value.base()) + 0x38 / 4;

                astia::log::info("gfx: i915 blt ctl=%x head=%x tail=%x start=%x",
                                 *ring_ctl, *ring_head, *ring_tail, *ring_start);

                _gt_registers  = static_cast<hw::mmio_mapping&&>(gt.value);
                _render_ack    = static_cast<hw::mmio_mapping&&>(render_ack.value);
                _gt_ack        = static_cast<hw::mmio_mapping&&>(gt_ack.value);
                _blt_registers = static_cast<hw::mmio_mapping&&>(blt.value);
                _blt_ready     = true;

                return true;
            }

            bool locate_scanout() {
                auto regs = hw::mmio_mapping::map(_gttmmio + plane_window_base,
                                                  plane_window_bytes);
                if (!regs) {
                    astia::log::warning("gfx: plane registers unavailable");

                    return false;
                }

                auto* window = static_cast<volatile u32*>(regs.value.base());

                const u32 expected_stride =
                    _pitch >= 64 ? static_cast<u32>(_pitch / 64) : 0;

                bool candidate_valid = false;
                u32  candidate_local = 0;
                u32  candidate_ctl   = 0;

                for (const u32 pipe : pipe_bases) {
                    for (u32 plane = 0; plane < planes_per_pipe; ++plane) {
                        const u32 ctl_offset = pipe + plane_first_offset + plane * 0x100;
                        const u32 local      = ctl_offset - plane_window_base;

                        const u32 ctl     = window[local / 4];
                        const u32 stride  = window[(local + plane_stride_delta) / 4];
                        const u32 address = window[(local + plane_surf_delta) / 4];

                        const u64 physical = address & pte_address_mask;

                        if (!candidate_valid && (ctl & plane_tiling_mask) == 0 &&
                            (ctl & 0x0F000000u) != 0 && stride == expected_stride) {
                            candidate_valid = true;
                            candidate_local = local;
                            candidate_ctl   = ctl;
                        }

                        if ((ctl & plane_enable) == 0 || (ctl & plane_tiling_mask) != 0)
                            continue;

                        if (physical < _aperture ||
                            physical >= _aperture_base + aperture_limit)
                            continue;

                        _surf_register   = window + (local + plane_surf_delta) / 4;
                        _offset_register = window + (local + plane_offset_delta) / 4;
                        _scanout_base    = physical;
                        _scanout_mapping = static_cast<hw::mmio_mapping&&>(regs.value);

                        astia::log::info("gfx: i915 scanout pipe=%x plane=%u surf=%llx",
                                         pipe, plane + 1,
                                         static_cast<unsigned long long>(physical));

                        return true;
                    }
                }

                if (candidate_valid) {
                    // The aperture is demonstrably on screen.  Adopt the only
                    // plane programmed with the framebuffer pitch without
                    // touching SURF: a surface write latches the old
                    // stolen-memory translations before the GTT rewrite.
                    _surf_register = window + (candidate_local + plane_surf_delta) / 4;
                    _offset_register =
                        window + (candidate_local + plane_offset_delta) / 4;
                    _scanout_base    = _aperture;
                    _scanout_mapping = static_cast<hw::mmio_mapping&&>(regs.value);

                    astia::log::info("gfx: i915 scanout adopted ctl=%x stride=%u",
                                     candidate_ctl, expected_stride);

                    return true;
                }

                astia::log::warning("gfx: no enabled linear plane in aperture");

                return false;
            }

            record* free_record() {
                for (record& value : _records) {
                    if (!value.used)
                        return &value;
                }

                return nullptr;
            }

            record* find_record(u32 handle) {
                for (record& value : _records) {
                    if (value.used && value.handle == handle)
                        return &value;
                }

                return nullptr;
            }

            u32 allocate_handle() {
                const u32 result = _next_handle++;

                if (_next_handle == 0)
                    _next_handle = 1;

                return result;
            }

            u64                            _gttmmio       = 0;
            u64                            _aperture_base = 0;
            u64                            _aperture      = 0;
            u64                            _scanout_base  = 0;
            usz                            _visible_size  = 0;
            u32                            _pitch         = 0;
            u32                            _width         = 0;
            u32                            _height        = 0;
            boot::framebuffer_pixel_format _format =
                boot::framebuffer_pixel_format::bgrx8888;

            volatile u32*    _surf_register   = nullptr;
            volatile u32*    _offset_register = nullptr;
            hw::mmio_mapping _scanout_mapping{};

            hw::mmio_mapping _gt_registers{};
            hw::mmio_mapping _render_ack{};
            hw::mmio_mapping _gt_ack{};
            hw::mmio_mapping _blt_registers{};
            bool             _blt_ready = false;

            record _records[max_surfaces]{};
            u32    _next_handle = 1;
        };

        class boot_framebuffer final : public device {
            public:
            bool initialize(const boot::framebuffer_info& info) {
                if (!info.valid())
                    return false;

                const usz bytes = static_cast<usz>(info.pitch) * info.height;

                auto mapping =
                    hw::mmio_mapping::map_framebuffer(info.physical_address, bytes);

                if (!mapping)
                    return false;

                _mapping  = static_cast<hw::mmio_mapping&&>(mapping.value);
                _pixels   = _mapping.base();
                _physical = info.physical_address;
                _size     = bytes;
                _pitch    = info.pitch;
                _width    = info.width;
                _height   = info.height;
                _format   = info.pixel_format;

                return true;
            }

            const char* name() const override {
                return "boot-framebuffer";
            }

            optional<surface> alloc_surface(const surface_desc&) override {
                if (!_mapping.valid())
                    return error_t::enosys;

                surface_info info{};

                info.width       = _width;
                info.height      = _height;
                info.pitch       = _pitch;
                info.ring_rows   = 0;
                info.row_bytes   = 0;
                info.format      = _format;
                info.physical    = _physical;
                info.gpu_address = _physical;
                info.size        = _size;
                info.pixels      = _pixels;

                return make_surface(1, info);
            }

            bool pan(u32, u32) override {
                return false;
            }

            bool scanout(u32, u32, u32) override {
                return false;
            }

            bool flush() override {
                asm volatile("sfence" ::: "memory");

                return true;
            }

            void release_surface(u32) override {
                // The aperture mapping belongs to the device.
            }

            private:
            hw::mmio_mapping               _mapping{};
            volatile void*                 _pixels   = nullptr;
            u64                            _physical = 0;
            usz                            _size     = 0;
            u32                            _pitch    = 0;
            u32                            _width    = 0;
            u32                            _height   = 0;
            boot::framebuffer_pixel_format _format =
                boot::framebuffer_pixel_format::bgrx8888;
        };

        i915_display     i915_device;
        boot_framebuffer boot_device;

        /// PCI identity of the display function.  The early console path
        /// brings the display up before the scheduler exists, so this driver
        /// binds during pci_enumerate() and records the ownership.
        class i915_pci_driver final : public hw::driver {
            public:
            const char* name() const override {
                return "i915";
            }

            bool match(const hw::device_info& info) const override {
                const auto* pci = hw::pci_device_info::get(info);

                return pci != nullptr && pci->device().vendor_id == 0x8086 &&
                       pci->device().class_code == 0x03;
            }

            core::task<i64> probe(const hw::device_info&) override {
                co_return 0;
            }

            core::task<i64> start(const hw::device_info&) override {
                co_return 0;
            }

            core::task<void> stop(const hw::device_info&) override {
                co_return error_t::enone;
            }

            core::task<void> remove(const hw::device_info&) override {
                co_return error_t::enone;
            }

            hw::product_handle publish(const hw::device_info&) override {
                return {};
            }
        };

        i915_pci_driver pci_driver;
    } // namespace

    bool gfx_register_i915_driver(init::context&) {
        hw::driver_handle handle{};

        return hw::drivers().register_driver(pci_driver, handle, hw::kernel_owner,
                                             hw::driver_resource_mmio) == 0;
    }

    namespace detail {
        device* probe_i915(const boot::framebuffer_info& info) {
            return i915_device.initialize(info) ? &i915_device : nullptr;
        }

        device* probe_boot(const boot::framebuffer_info& info) {
            return boot_device.initialize(info) ? &boot_device : nullptr;
        }
    } // namespace detail
} // namespace astia::gfx

ASTIA_INIT_STEP(devices, gfx_i915, astia::gfx::gfx_register_i915_driver, "paging")
