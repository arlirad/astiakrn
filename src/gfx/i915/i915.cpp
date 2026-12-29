#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"gfx">::child<"i915">;
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/mm/phys_region.hpp>

#include "../virtio_gpu.hpp"
#include "internal.hpp"
#include "vblank_timer.hpp"

namespace astia::gfx {
    namespace {
        constexpr u64 pte_address_mask = 0x000FFFFFFFFFF000ull;
        constexpr u64 pte_present      = 1ull;
        constexpr usz page_bytes       = 4096;
        constexpr u64 aperture_limit   = 0x20000000ull;

        // Gen9 plane register layout for pipes A-C, planes 1-3.
        constexpr u32 pipe_bases[]       = {0x70000, 0x71000, 0x72000};
        constexpr u32 plane_first_offset = 0x180;
        constexpr u32 plane_stride_delta = 0x08;
        constexpr u32 plane_surf_delta   = 0x1C;
        constexpr u32 plane_offset_delta = 0x24;
        constexpr u32 planes_per_pipe    = 3;
        constexpr u32 plane_window_base  = 0x70000;
        constexpr u32 plane_window_bytes = 0x3000;
        constexpr u32 plane_enable       = 1u << 31;
        constexpr u32 plane_tiling_mask  = 7u << 10;

        // Gen8/9 display interrupt registers (Linux i915_reg.h).
        constexpr u32 display_engine_base  = 0x44000;
        constexpr u32 display_engine_bytes = 0x1000;
        constexpr u32 de_iir_delta         = 0x08;
        constexpr u32 de_ier_delta         = 0x0c;
        constexpr u32 de_imr_delta         = 0x04;
        constexpr u32 master_irq_register  = 0x44200;
        constexpr u32 master_irq_control   = 1u << 31;
        constexpr u32 pipe_irq_base        = 0x44400;
        constexpr u32 pipe_irq_delta       = 0x10;
        constexpr u32 pipe_stat_delta      = 0x24;
        constexpr u32 pipe_stat_stride     = 0x1000;
        constexpr u32 gen8_pipe_vblank     = 1u << 0;
        constexpr u32 pipe_vblank_status   = 1u << 1;
        constexpr u32 pipe_vblank_enable   = 1u << 17;
        constexpr u32 pipestat_enable_mask = 0x7fff0000u;
        constexpr u32 pipestat_status_mask = 0x0000ffffu;

        constexpr u32 gen8_de_pipe_irq(u32 pipe) {
            return 1u << (16 + pipe);
        }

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
                _scanout_base  = _aperture;
                _width         = info.width;
                _height        = info.height;
                _format        = info.pixel_format;

                if (_visible_size == 0)
                    return false;

                if (!locate_scanout())
                    return false;

                auto gtt_window = hw::mmio_mapping::map(
                    _gttmmio + 0x800000,
                    static_cast<usz>(aperture_limit / page_bytes) * sizeof(u64));
                if (gtt_window)
                    _gtt_window = static_cast<hw::mmio_mapping&&>(gtt_window.value);

                auto de_registers = hw::mmio_mapping::map(_gttmmio + display_engine_base,
                                                          display_engine_bytes);
                if (de_registers) {
                    _de_registers = static_cast<hw::mmio_mapping&&>(de_registers.value);

                    auto* base = static_cast<volatile u32*>(_de_registers.base());

                    _master_irq = base + (master_irq_register - display_engine_base) / 4;

                    const u32 pipe_base = pipe_irq_base + _pipe_index * pipe_irq_delta;

                    _pipe_iir =
                        base + (pipe_base + de_iir_delta - display_engine_base) / 4;
                    _pipe_ier =
                        base + (pipe_base + de_ier_delta - display_engine_base) / 4;
                    _pipe_imr =
                        base + (pipe_base + de_imr_delta - display_engine_base) / 4;

                    if (_scanout_mapping.valid())
                        _pipe_stat =
                            static_cast<volatile u32*>(_scanout_mapping.base()) +
                            (pipe_stat_delta + _pipe_index * pipe_stat_stride) / 4;
                }

                (void) probe_blt();

                logs::info("gtt=%llx aperture=%llx surf=%llx ring-ready",
                           static_cast<unsigned long long>(_gttmmio),
                           static_cast<unsigned long long>(_aperture),
                           static_cast<unsigned long long>(_scanout_base));

                return true;
            }

            const char* name() const override {
                return "i915-display";
            }

            mode_info display_mode() const override {
                return mode_info{_width, _height, _pitch, _format};
            }

            optional<surface> alloc_surface(const surface_desc& desc) override {
                if (desc.width == 0 || desc.height == 0)
                    return error_t::einval;

                const u32 pitch = desc.pitch != 0 ? desc.pitch : desc.width * 4;
                const usz bytes = static_cast<usz>(pitch) * desc.height;
                const usz pages = (bytes + page_bytes - 1) / page_bytes;

                if (pages == 0 || pages > 0x40000)
                    return error_t::erange;

                record* slot = free_record();

                if (slot == nullptr)
                    return error_t::enospc;

                const u64 frame = mm::kernel_frames().alloc(pages);

                if (frame == mm::allocator::invalid_frame)
                    return error_t::enomem;

                mm::phys_region* const region = mm::phys_region::adopt(frame, pages);

                if (region == nullptr) {
                    mm::kernel_frames().release(frame, pages);

                    return error_t::enomem;
                }

                auto wc = hw::mmio_mapping::map_write_combining(frame, bytes);
                if (!wc) {
                    region->release();

                    return error_t::enomem;
                }

                slot->used             = true;
                slot->handle           = allocate_handle();
                slot->frame            = frame;
                slot->pages            = pages;
                slot->region           = region;
                slot->mapping          = static_cast<hw::mmio_mapping&&>(wc.value);
                slot->info             = surface_info{};
                slot->info.width       = desc.width;
                slot->info.height      = desc.height;
                slot->info.pitch       = pitch;
                slot->info.format      = desc.format;
                slot->info.physical    = frame;
                slot->info.gpu_address = 0;
                slot->info.size        = bytes;
                slot->info.pixels      = slot->mapping.base();

                return make_surface(slot->handle, slot->info);
            }

            optional<scanout> create_scanout(const scanout_desc& desc) override {
                if (desc.width == 0 || desc.visible_height == 0 || desc.pitch == 0 ||
                    desc.ring_rows == 0 || desc.row_height == 0)
                    return error_t::einval;

                const u64 row_bytes_64 = static_cast<u64>(desc.pitch) * desc.row_height;

                if (row_bytes_64 == 0 || row_bytes_64 > ~u32{0} ||
                    row_bytes_64 % page_bytes != 0)
                    return error_t::einval;

                const u32 row_bytes  = static_cast<u32>(row_bytes_64);
                const u64 ring_bytes = static_cast<u64>(desc.ring_rows) * row_bytes;

                if (ring_bytes / row_bytes != desc.ring_rows)
                    return error_t::erange;

                const usz ring_pages = static_cast<usz>(ring_bytes) / page_bytes;
                const usz visible_size =
                    static_cast<usz>(desc.pitch) * desc.visible_height;
                const usz visible_pages = (visible_size + page_bytes - 1) / page_bytes;
                const usz mapped_pages  = ring_pages + visible_pages;
                const u64 delta         = _scanout_base - _aperture_base;
                const u64 first         = delta / page_bytes;

                if (ring_pages == 0 || ring_pages > 0x40000 || mapped_pages > 0x40000 ||
                    first + mapped_pages > 0x20000 || ring_bytes > aperture_limit - delta)
                    return error_t::erange;

                record* slot = free_record();

                if (slot == nullptr)
                    return error_t::enospc;

                const u64 frame = mm::kernel_frames().alloc(ring_pages);

                if (frame == mm::allocator::invalid_frame)
                    return error_t::enomem;

                astia::arch::cpu::flush_write_combining();

                auto wc = hw::mmio_mapping::map_write_combining(frame, ring_bytes);
                if (!wc) {
                    mm::kernel_frames().release(frame, ring_pages);

                    return error_t::enomem;
                }

                auto* bytes = static_cast<volatile u8*>(wc.value.base());

                usz offset = 0;

                for (; offset + sizeof(u64) <= ring_bytes; offset += sizeof(u64))
                    *reinterpret_cast<volatile u64*>(bytes + offset) = 0;

                for (; offset < ring_bytes; ++offset)
                    bytes[offset] = 0;

                astia::arch::cpu::store_fence();

                auto* ptes = static_cast<volatile u64*>(_gtt_window.base());

                if (ptes == nullptr) {
                    mm::kernel_frames().release(frame, ring_pages);

                    return error_t::enodev;
                }

                for (usz index = 0; index < mapped_pages; ++index) {
                    const usz source = index % ring_pages;

                    ptes[first + index] =
                        ((frame + static_cast<u64>(source) * page_bytes) &
                         pte_address_mask) |
                        pte_present;
                }

                astia::arch::cpu::full_fence();

                auto flush = hw::mmio_mapping::map(_gttmmio + 0x101008, 4);

                if (flush) {
                    auto* control = static_cast<volatile u32*>(flush.value.base());

                    *control = 1;

                    astia::arch::cpu::full_fence();
                }

                // Aperture space above the console ring is free for flips.
                _gtt_cursor = static_cast<u32>(first + mapped_pages);

                const u64 height = static_cast<u64>(desc.ring_rows) * desc.row_height;

                if (height == 0 || height > ~u32{0}) {
                    mm::kernel_frames().release(frame, ring_pages);

                    return error_t::erange;
                }

                slot->used             = true;
                slot->handle           = allocate_handle();
                slot->frame            = frame;
                slot->pages            = ring_pages;
                slot->gtt_mapped       = true;
                slot->gtt_page         = static_cast<u32>(first);
                slot->mapping          = static_cast<hw::mmio_mapping&&>(wc.value);
                slot->info             = surface_info{};
                slot->info.width       = desc.width;
                slot->info.height      = static_cast<u32>(height);
                slot->info.pitch       = desc.pitch;
                slot->info.format      = desc.format;
                slot->info.physical    = frame;
                slot->info.gpu_address = _scanout_base;
                slot->info.size        = static_cast<usz>(ring_bytes);
                slot->info.pixels      = slot->mapping.base();

                auto   target = make_surface(slot->handle, slot->info);
                canvas view{};
                view.pixels = target.pixels();
                view.width  = desc.width;
                view.height = static_cast<u32>(height);
                view.pitch  = desc.pitch;
                view.format = desc.format;

                logs::info("scanout %ux%u ring=%u", desc.width, static_cast<u32>(height),
                           desc.ring_rows);

                return make_scanout(static_cast<surface&&>(target), view, desc.ring_rows,
                                    row_bytes);
            }

            bool pan(u32 handle, u32 source_y) override {
                record* slot = find_record(handle);

                if (slot == nullptr || _offset_register == nullptr || source_y > 0xFFFF)
                    return false;

                *_offset_register = source_y << 16;

                astia::arch::cpu::full_fence();

                return true;
            }

            bool present_surface(surface& source) override {
                record* slot = find_record(source.handle());

                if (slot == nullptr || _surf_register == nullptr ||
                    _offset_register == nullptr)
                    return false;

                if (!ensure_gtt(*slot))
                    return false;

                const u32 current = *_surf_register;

                *_surf_register = (slot->info.gpu_address & pte_address_mask) |
                                  (current & ~pte_address_mask);
                *_offset_register = 0;
                _flipped          = true;

                astia::arch::cpu::full_fence();

                return true;
            }

            bool set_vblank_handler(vblank_handler handler, void* context) override {
                if (_pipe_ier == nullptr || _pipe_imr == nullptr ||
                    _pipe_stat == nullptr || _master_irq == nullptr)
                    return false;

                _vblank_handler = handler;
                _vblank_context = context;

                *_pipe_imr  = *_pipe_imr & ~gen8_pipe_vblank;
                *_pipe_ier  = gen8_pipe_vblank;
                *_pipe_stat = (*_pipe_stat & pipestat_enable_mask) | pipe_vblank_enable |
                              pipe_vblank_status;
                *_master_irq = master_irq_control;

                astia::arch::cpu::full_fence();

                return true;
            }

            void clear_vblank_handler() override {
                _vblank_handler = nullptr;
                _vblank_context = nullptr;

                if (_pipe_ier == nullptr || _pipe_stat == nullptr ||
                    _master_irq == nullptr)
                    return;

                *_pipe_ier   = 0;
                *_pipe_stat  = (*_pipe_stat & pipestat_enable_mask) & ~pipe_vblank_enable;
                *_master_irq = 0;

                // Hand the plane back to the console: the ring at
                // _scanout_base is still mapped, so point SURF there and
                // reset the pan before the console redraws.
                if (_flipped && _surf_register != nullptr &&
                    _offset_register != nullptr) {
                    const u32 current = *_surf_register;

                    *_surf_register = (_scanout_base & pte_address_mask) |
                                      (current & ~pte_address_mask);
                    *_offset_register = 0;
                    _flipped          = false;
                }

                astia::arch::cpu::full_fence();
            }

            void notify_vblank() override {
                if (_master_irq == nullptr || _pipe_iir == nullptr ||
                    _pipe_stat == nullptr)
                    return;

                const u32 master = *_master_irq;

                if ((master & gen8_de_pipe_irq(_pipe_index)) == 0)
                    return;

                const u32 iir = *_pipe_iir;

                *_pipe_iir = iir;

                if ((iir & gen8_pipe_vblank) == 0) {
                    *_master_irq = master_irq_control;

                    return;
                }

                const u32 status = *_pipe_stat & pipestat_status_mask;

                // Writing the status bits back clears them.
                *_pipe_stat = status;

                if ((status & pipe_vblank_status) != 0 && _vblank_handler != nullptr)
                    _vblank_handler(_vblank_context);

                *_master_irq = master_irq_control;
            }

            bool flush() override {
                astia::arch::cpu::store_fence();

                return true;
            }

            void release_surface(u32 handle) override {
                record* slot = find_record(handle);

                if (slot == nullptr)
                    return;

                // If this buffer is on the plane, hand the plane back to the
                // console ring before its GTT entries go away.
                if (_flipped && slot->gtt_mapped && _surf_register != nullptr) {
                    const u32 current = *_surf_register;

                    if ((current & pte_address_mask) ==
                        (slot->info.gpu_address & pte_address_mask)) {
                        *_surf_register = (_scanout_base & pte_address_mask) |
                                          (current & ~pte_address_mask);

                        if (_offset_register != nullptr)
                            *_offset_register = 0;

                        _flipped = false;

                        astia::arch::cpu::full_fence();
                    }
                }

                release_gtt(*slot);

                if (slot->region != nullptr) {
                    slot->region->release();

                    slot->region = nullptr;
                }
                else if (slot->frame != 0) {
                    mm::kernel_frames().release(slot->frame, slot->pages);
                }

                slot->mapping = {};
                slot->info    = {};
                slot->frame   = 0;
                slot->pages   = 0;
                slot->used    = false;
                slot->handle  = 0;
            }

            mm::phys_region* surface_region(u32 handle) override {
                record* slot = find_record(handle);

                return slot != nullptr ? slot->region : nullptr;
            }

            private:
            struct record {
                bool             used       = false;
                u32              handle     = 0;
                u64              frame      = 0;
                usz              pages      = 0;
                bool             gtt_mapped = false;
                bool             gtt_owned  = false;
                u32              gtt_page   = 0;
                mm::phys_region* region     = nullptr;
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
                    logs::warning("blt registers unavailable");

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

                astia::arch::cpu::full_fence();

                u32 render  = 0;
                u32 blitter = 0;

                for (u32 spin = 0; spin < 2000000; ++spin) {
                    render  = *render_ack_value;
                    blitter = *gt_ack_value;

                    if ((render & 1) != 0 && (blitter & 1) != 0)
                        break;

                    astia::arch::cpu::relax();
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

                        astia::arch::cpu::relax();
                    }

                    *render_request |= 0x8000;
                    *gt_request |= 0x8000;

                    for (u32 spin = 0; spin < 200000; ++spin) {
                        astia::arch::cpu::relax();
                    }

                    for (u32 spin = 0; spin < 200000; ++spin) {
                        render  = *render_ack_value;
                        blitter = *gt_ack_value;

                        if ((render & 0x8000) != 0 && (blitter & 0x8000) != 0)
                            break;

                        astia::arch::cpu::relax();
                    }

                    *render_request &= ~0x8000u;
                    *gt_request &= ~0x8000u;
                }

                render  = *render_ack_value;
                blitter = *gt_ack_value;

                logs::info("blt forcewake render=%x gt=%x", render, blitter);

                if ((render & 1) == 0 || (blitter & 1) == 0) {
                    *render_request = 0;
                    *gt_request     = 0;

                    astia::arch::cpu::full_fence();

                    return false;
                }

                auto blt = hw::mmio_mapping::map(_gttmmio + 0x22000, 0x1000);
                if (!blt) {
                    logs::warning("blt ring unavailable");

                    *render_request = 0;
                    *gt_request     = 0;

                    return false;
                }

                auto* ring_ctl  = static_cast<volatile u32*>(blt.value.base()) + 0x3C / 4;
                auto* ring_head = static_cast<volatile u32*>(blt.value.base()) + 0x34 / 4;
                auto* ring_tail = static_cast<volatile u32*>(blt.value.base()) + 0x30 / 4;
                auto* ring_start =
                    static_cast<volatile u32*>(blt.value.base()) + 0x38 / 4;

                logs::info("blt ctl=%x head=%x tail=%x start=%x", *ring_ctl, *ring_head,
                           *ring_tail, *ring_start);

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
                    logs::warning("plane registers unavailable");

                    return false;
                }

                auto* window = static_cast<volatile u32*>(regs.value.base());

                const u32 expected_stride =
                    _pitch >= 64 ? static_cast<u32>(_pitch / 64) : 0;

                bool candidate_valid = false;
                u32  candidate_local = 0;
                u32  candidate_ctl   = 0;
                u32  candidate_pipe  = 0;
                u32  pipe_index      = 0;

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
                            candidate_pipe  = pipe_index;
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
                        _pipe_index      = pipe_index;

                        logs::info("scanout pipe=%x plane=%u surf=%llx", pipe, plane + 1,
                                   static_cast<unsigned long long>(physical));

                        return true;
                    }

                    ++pipe_index;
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
                    _pipe_index      = candidate_pipe;

                    logs::info("scanout adopted ctl=%x stride=%u", candidate_ctl,
                               expected_stride);

                    return true;
                }

                logs::warning("no enabled linear plane in aperture");

                return false;
            }

            bool ensure_gtt(record& slot) {
                if (slot.gtt_mapped)
                    return slot.info.gpu_address != 0;

                auto* ptes = static_cast<volatile u64*>(_gtt_window.base());

                if (ptes == nullptr || _gtt_cursor == 0)
                    return false;

                u32 first = 0;

                for (u32 index = 0; index < _gtt_free_count; ++index) {
                    if (_gtt_free[index].pages < slot.pages)
                        continue;

                    first = _gtt_free[index].first;

                    _gtt_free[index].first += static_cast<u32>(slot.pages);
                    _gtt_free[index].pages -= static_cast<u32>(slot.pages);

                    if (_gtt_free[index].pages == 0)
                        _gtt_free[index] = _gtt_free[--_gtt_free_count];

                    break;
                }

                if (first == 0) {
                    if (_gtt_cursor + slot.pages > aperture_limit / page_bytes)
                        return false;

                    first = _gtt_cursor;
                    _gtt_cursor += static_cast<u32>(slot.pages);
                }

                for (usz index = 0; index < slot.pages; ++index) {
                    ptes[first + index] =
                        ((slot.frame + static_cast<u64>(index) * page_bytes) &
                         pte_address_mask) |
                        pte_present;
                }

                slot.gtt_page   = first;
                slot.gtt_mapped = true;
                slot.gtt_owned  = true;
                slot.info.gpu_address =
                    _aperture_base + static_cast<u64>(first) * page_bytes;

                astia::arch::cpu::full_fence();
                (void) flush_gtt();

                return true;
            }

            bool flush_gtt() {
                auto flush = hw::mmio_mapping::map(_gttmmio + 0x101008, 4);
                if (!flush)
                    return false;

                *static_cast<volatile u32*>(flush.value.base()) = 1;

                astia::arch::cpu::full_fence();

                return true;
            }

            void release_gtt(record& slot) {
                if (!slot.gtt_owned)
                    return;

                auto* ptes = static_cast<volatile u64*>(_gtt_window.base());
                if (ptes != nullptr) {
                    for (usz index = 0; index < slot.pages; ++index) {
                        ptes[slot.gtt_page + index] = 0;
                    }

                    astia::arch::cpu::full_fence();
                    (void) flush_gtt();
                }

                if (_gtt_free_count < max_gtt_ranges) {
                    _gtt_free[_gtt_free_count].first = slot.gtt_page;
                    _gtt_free[_gtt_free_count].pages = static_cast<u32>(slot.pages);

                    ++_gtt_free_count;
                }

                slot.gtt_owned        = false;
                slot.gtt_mapped       = false;
                slot.gtt_page         = 0;
                slot.info.gpu_address = 0;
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
            hw::mmio_mapping _gtt_window{};
            u32              _gtt_cursor = 0;
            bool             _flipped    = false;

            struct gtt_range {
                u32 first = 0;
                u32 pages = 0;
            };

            static constexpr u32 max_gtt_ranges = 8;

            gtt_range _gtt_free[max_gtt_ranges]{};
            u32       _gtt_free_count = 0;

            hw::mmio_mapping _de_registers{};
            volatile u32*    _master_irq     = nullptr;
            volatile u32*    _pipe_iir       = nullptr;
            volatile u32*    _pipe_ier       = nullptr;
            volatile u32*    _pipe_imr       = nullptr;
            volatile u32*    _pipe_stat      = nullptr;
            vblank_handler   _vblank_handler = nullptr;
            void*            _vblank_context = nullptr;
            u32              _pipe_index     = 0;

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

                if (!mapping) {
                    logs::error("boot framebuffer map failed: paddr=%llx bytes=%llu",
                                static_cast<unsigned long long>(info.physical_address),
                                static_cast<unsigned long long>(bytes));

                    return false;
                }

                _mapping  = static_cast<hw::mmio_mapping&&>(mapping.value);
                _pixels   = _mapping.base();
                _physical = info.physical_address;
                _size     = bytes;
                _pitch    = info.pitch;
                _width    = info.width;
                _height   = info.height;
                _format   = info.pixel_format;

                // Only the emulated QEMU VGA models lack a display interrupt:
                // pace those from the timer.  Real framebuffers keep their own
                // timing (or go through the software completion path).
                hw::pci_bdf vga{};

                if (find_vga(vga)) {
                    u32 identity = 0;

                    if (hw::pci_config_read32(vga, 0, identity)) {
                        const u16 vendor = static_cast<u16>(identity & 0xffff);
                        const u16 device = static_cast<u16>(identity >> 16);

                        _qemu_vga =
                            (vendor == 0x1234 && device == 0x1111) ||
                            (vendor == 0x1af4 && (device == 0x1050 || device == 0x1040));

                        if (vendor == 0x1af4 && (device == 0x1050 || device == 0x1040))
                            (void) _virtio_gpu.initialize(vga);
                    }
                }

                logs::info("vblank source: %s", _qemu_vga ? "qemu timer" : "none");

                // Interact through a cacheable copy in RAM: reading pixels
                // back from the device mapping is what makes scrolling slow.
                // The flush copies the whole visible area with wide stores
                // into the write-combining mapping.
                const usz pages = (bytes + page_bytes - 1) / page_bytes;
                const u64 frame = mm::kernel_frames().alloc(pages);

                if (frame != mm::allocator::invalid_frame &&
                    _shadow_mapping.map(
                        frame, pages * page_bytes,
                        mm::mapping_flags::present | mm::mapping_flags::writable |
                            mm::mapping_flags::global | mm::mapping_flags::no_execute)) {
                    _shadow = static_cast<u8*>(_shadow_mapping.mapped_address());
                }
                else if (frame != mm::allocator::invalid_frame) {
                    mm::kernel_frames().release(frame, pages);
                }

                return true;
            }

            const char* name() const override {
                return "boot-framebuffer";
            }

            mode_info display_mode() const override {
                return mode_info{_width, _height, _pitch, _format};
            }

            optional<surface> alloc_surface(const surface_desc& desc) override {
                if (desc.width == 0 || desc.height == 0)
                    return error_t::einval;

                const u32 pitch = desc.pitch != 0 ? desc.pitch : desc.width * 4;
                const usz bytes = static_cast<usz>(pitch) * desc.height;
                const usz pages = (bytes + page_bytes - 1) / page_bytes;

                slot* entry = free_slot();

                if (entry == nullptr)
                    return error_t::enospc;

                const u64 frame = mm::kernel_frames().alloc(pages);

                if (frame == mm::allocator::invalid_frame)
                    return error_t::enomem;

                mm::phys_region* const region = mm::phys_region::adopt(frame, pages);

                if (region == nullptr) {
                    mm::kernel_frames().release(frame, pages);

                    return error_t::enomem;
                }

                auto wc = hw::mmio_mapping::map_write_combining(frame, bytes);
                if (!wc) {
                    region->release();

                    return error_t::enomem;
                }

                entry->used    = true;
                entry->handle  = _next_handle++;
                entry->region  = region;
                entry->mapping = static_cast<hw::mmio_mapping&&>(wc.value);
                entry->info    = surface_info{};

                entry->info.width       = desc.width;
                entry->info.height      = desc.height;
                entry->info.pitch       = pitch;
                entry->info.format      = desc.format;
                entry->info.physical    = frame;
                entry->info.gpu_address = 0;
                entry->info.size        = bytes;
                entry->info.pixels      = entry->mapping.base();

                return make_surface(entry->handle, entry->info);
            }

            optional<scanout> create_scanout(const scanout_desc&) override {
                optional<surface> target = aperture_surface();

                if (!target)
                    return target.error;

                canvas view{};
                view.pixels =
                    _shadow != nullptr ? static_cast<volatile void*>(_shadow) : _pixels;
                view.width  = _width;
                view.height = _height;
                view.pitch  = _pitch;
                view.format = _format;

                return make_scanout(static_cast<surface&&>(target.value), view, 0, 0);
            }

            bool pan(u32, u32) override {
                return false;
            }

            bool flush() override {
                if (_shadow != nullptr) {
                    void* destination =
                        const_cast<void*>(static_cast<const volatile void*>(_pixels));

                    __builtin_memcpy(destination, _shadow, _size);
                }

                astia::arch::cpu::store_fence();

                return true;
            }

            gpu_adapter_info gpu_identity() const override {
                if (!_virtio_gpu.present())
                    return {};

                gpu_adapter_info info{};
                info.driver     = "virtio_gpu";
                info.pci_vendor = _virtio_gpu.vendor_id();
                info.pci_device = _virtio_gpu.device_id();

                return info;
            }

            bool gpu_query_param(gpu_param param, u64& value) const override {
                if (!_virtio_gpu.present())
                    return false;

                return _virtio_gpu.query_param(param, value);
            }

            bool gpu_query_capset_info(u32 index, gpu_capset_info& info) const override {
                if (!_virtio_gpu.present())
                    return false;

                return _virtio_gpu.capset_info(index, info);
            }

            bool gpu_query_capset(u32 id, u32 version, void* data, usz capacity,
                                  usz& size) override {
                if (!_virtio_gpu.present())
                    return false;

                return _virtio_gpu.capset(id, version, data, capacity, size);
            }

            bool create_gpu_object(const gpu_object_desc& desc,
                                   gpu_object_info&       info) override {
                if (!_virtio_gpu.present())
                    return false;

                return _virtio_gpu.create_object(desc, info);
            }

            void destroy_gpu_object(u32 handle) override {
                if (!_virtio_gpu.present())
                    return;

                _virtio_gpu.destroy_object(handle);
            }

            mm::phys_region* gpu_object_region(u32 handle) override {
                if (!_virtio_gpu.present())
                    return nullptr;

                return _virtio_gpu.object_region(handle);
            }

            u32 create_gpu_context(const gpu_context_desc& desc) override {
                if (!_virtio_gpu.present())
                    return 0;

                return _virtio_gpu.create_context(desc);
            }

            void destroy_gpu_context(u32 context) override {
                if (!_virtio_gpu.present())
                    return;

                _virtio_gpu.destroy_context(context);
            }

            bool submit_gpu(const gpu_submit& submit, u32& fence) override {
                if (!_virtio_gpu.present())
                    return false;

                return _virtio_gpu.submit(submit, fence);
            }

            bool gpu_fence_signaled(u32 fence) const override {
                if (!_virtio_gpu.present())
                    return false;

                return _virtio_gpu.fence_signaled(fence);
            }

            core::task<bool> wait_gpu_fence(u32 fence, core::cltoken token) override {
                (void) token;

                if (!_virtio_gpu.present())
                    co_return false;

                co_return _virtio_gpu.fence_signaled(fence);
            }

            void destroy_gpu_fence(u32 fence) override {
                if (!_virtio_gpu.present())
                    return;

                _virtio_gpu.destroy_fence(fence);
            }

            bool set_vblank_handler(vblank_handler handler, void* context) override {
                if (!_qemu_vga)
                    return false;

                return _vblank.set(handler, context);
            }

            void clear_vblank_handler() override {
                _vblank.clear();
            }

            void release_surface(u32 handle) override {
                if (handle == 0)
                    return;

                for (slot& entry : _slots) {
                    if (!entry.used || entry.handle != handle)
                        continue;

                    entry.mapping = {};

                    entry.region->release();

                    entry = {};

                    return;
                }
            }

            mm::phys_region* surface_region(u32 handle) override {
                if (handle == 0)
                    return nullptr;

                for (slot& entry : _slots) {
                    if (entry.used && entry.handle == handle)
                        return entry.region;
                }

                return nullptr;
            }

            private:
            struct slot {
                bool             used   = false;
                u32              handle = 0;
                mm::phys_region* region = nullptr;
                hw::mmio_mapping mapping{};
                surface_info     info{};
            };

            static constexpr u32 max_surfaces = 8;

            slot* free_slot() {
                for (slot& entry : _slots) {
                    if (!entry.used)
                        return &entry;
                }

                return nullptr;
            }

            optional<surface> aperture_surface() {
                if (!_mapping.valid())
                    return error_t::enosys;

                surface_info info{};

                info.width       = _width;
                info.height      = _height;
                info.pitch       = _pitch;
                info.format      = _format;
                info.physical    = _physical;
                info.gpu_address = _physical;
                info.size        = _size;
                info.pixels =
                    _shadow != nullptr ? static_cast<volatile void*>(_shadow) : _pixels;

                return make_surface(1, info);
            }

            hw::mmio_mapping               _mapping{};
            mm::kernel_mapping             _shadow_mapping{};
            volatile void*                 _pixels   = nullptr;
            u8*                            _shadow   = nullptr;
            u64                            _physical = 0;
            usz                            _size     = 0;
            u32                            _pitch    = 0;
            u32                            _width    = 0;
            u32                            _height   = 0;
            slot                           _slots[max_surfaces]{};
            u32                            _next_handle = 1;
            boot::framebuffer_pixel_format _format =
                boot::framebuffer_pixel_format::bgrx8888;
            detail::vblank_timer _vblank;
            virtio_gpu_engine    _virtio_gpu;
            bool                 _qemu_vga = false;
        };

        // Function-local: namespace-scope device objects would register
        // their destructors (and vtables) in .init_array, and the x86_64
        // entry runs no static constructors (astiakrn#419/#1255).  First use
        // is single-threaded (the boot init steps), and the kernel builds
        // with -fno-threadsafe-statics, so the .bss guards need no lock.
        i915_display& i915_device() {
            static i915_display value;

            return value;
        }

        // First use is single-threaded (boot), like i915_device().
        boot_framebuffer& boot_device() {
            static boot_framebuffer value;

            return value;
        }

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

        // Function-local for the same .init_array reason as i915_device();
        // first use is single-threaded (boot).
        i915_pci_driver& pci_driver() {
            static i915_pci_driver value;

            return value;
        }
    } // namespace

    core::task<void> gfx_register_i915_driver(init::context& ctx) {
        hw::driver_handle handle{};

        co_return (
            ctx.resolve<hw::driver_registry>()->register_driver(
                pci_driver(), handle, hw::kernel_owner, hw::driver_resource_mmio) == 0)
            ? astia::error_t::enone
            : astia::error_t::eio;
    }

    namespace detail {
        device* probe_i915(const boot::framebuffer_info& info) {
            return i915_device().initialize(info) ? &i915_device() : nullptr;
        }

        device* probe_boot(const boot::framebuffer_info& info) {
            return boot_device().initialize(info) ? &boot_device() : nullptr;
        }
    } // namespace detail
} // namespace astia::gfx

ASTIA_INIT_STEP(devices, gfx_i915, astia::gfx::gfx_register_i915_driver, "paging")
