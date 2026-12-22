#include <astia/gfx/device.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/mm/phys_region.hpp>

#include "internal.hpp"

// A plain linear framebuffer as a gfx device: the platform brings up the
// display controller, hands over the physical address, and this device
// exposes it as a scanout the console renders into.  Extra surfaces for
// renderers come from kernel frames.  No ring panning and no GPU: present()
// is a no-op because framebuffer mappings are uncached device memory.
namespace astia::gfx::detail {
    namespace {
        constexpr u32 max_surfaces = 8;

        u32 bytes_per_pixel(boot::framebuffer_pixel_format format) {
            return format == boot::framebuffer_pixel_format::rgb888 ||
                           format == boot::framebuffer_pixel_format::bgr888
                       ? 3
                       : 4;
        }

        class boot_linear_device final : public device {
            public:
            void attach(const boot::framebuffer_info& info) {
                _boot = info;
            }

            const char* name() const override {
                return "boot-framebuffer";
            }

            mode_info display_mode() const override {
                if (!_boot.valid())
                    return {};

                return mode_info{_boot.width, _boot.height, _boot.pitch,
                                 _boot.pixel_format};
            }

            optional<surface> alloc_surface(const surface_desc& desc) override {
                if (desc.width == 0 || desc.height == 0)
                    return error_t::einval;

                const u32 pitch = desc.pitch != 0
                                      ? desc.pitch
                                      : desc.width * bytes_per_pixel(desc.format);

                if (pitch < desc.width * bytes_per_pixel(desc.format))
                    return error_t::einval;

                const u64 bytes = static_cast<u64>(pitch) * desc.height;
                const usz pages =
                    static_cast<usz>((bytes + mm::page_size - 1) / mm::page_size);

                slot* const entry = free_slot();

                if (entry == nullptr)
                    return error_t::enomem;

                mm::phys_region* const region = mm::phys_region::create(pages, false);

                if (region == nullptr)
                    return error_t::enomem;

                auto mapping = hw::mmio_mapping::map_framebuffer(region->base(),
                                                                 pages * mm::page_size);

                if (!mapping) {
                    region->release();

                    return mapping.error;
                }

                entry->active           = true;
                entry->handle           = next_handle();
                entry->region           = region;
                entry->mapping          = static_cast<hw::mmio_mapping&&>(mapping.value);
                entry->info             = {};
                entry->info.width       = desc.width;
                entry->info.height      = desc.height;
                entry->info.pitch       = pitch;
                entry->info.format      = desc.format;
                entry->info.physical    = region->base();
                entry->info.gpu_address = region->base();
                entry->info.size        = pages * mm::page_size;
                entry->info.pixels      = entry->mapping.base();

                return make_surface(entry->handle, entry->info);
            }

            optional<scanout> create_scanout(const scanout_desc& desc) override {
                if (desc.width == 0 || desc.visible_height == 0)
                    return error_t::einval;

                if (!_boot.valid())
                    return error_t::enodev;

                // The console asks for the platform's own scanout; anything
                // else would silently render into a different buffer than the
                // one the display scans out.
                if (desc.width != _boot.width || desc.visible_height > _boot.height ||
                    (desc.pitch != 0 && desc.pitch != _boot.pitch) ||
                    desc.format != _boot.pixel_format)
                    return error_t::einval;

                if (!_boot_mapping.valid()) {
                    _boot_bytes = static_cast<u64>(_boot.pitch) * _boot.height;

                    auto mapping = _boot.cpu_cached
                                       ? hw::mmio_mapping::map_framebuffer_cached(
                                             _boot.physical_address, _boot_bytes)
                                       : hw::mmio_mapping::map_framebuffer(
                                             _boot.physical_address, _boot_bytes);

                    if (!mapping)
                        return mapping.error;

                    _boot_mapping = static_cast<hw::mmio_mapping&&>(mapping.value);
                }

                surface_info target{};
                target.width       = _boot.width;
                target.height      = _boot.height;
                target.pitch       = _boot.pitch;
                target.format      = _boot.pixel_format;
                target.physical    = _boot.physical_address;
                target.gpu_address = _boot.physical_address;
                target.size        = static_cast<usz>(_boot.pitch) * _boot.height;
                target.pixels      = _boot_mapping.base();

                surface mine = make_surface(0, target);

                canvas view{};
                view.pixels = target.pixels;
                view.width  = target.width;
                view.height = target.height;
                view.pitch  = target.pitch;
                view.format = target.format;

                return make_scanout(static_cast<surface&&>(mine), view, 0, 0);
            }

            bool pan(u32, u32) override {
                return false;
            }

            bool flush() override {
                // A cached mapping needs its dirty lines written back before
                // the display engine reads the buffer; the platform owns the
                // cache maintenance.
                if (_boot.cpu_cached && _boot_mapping.valid())
                    detail::boot_flush(
                        reinterpret_cast<u64>(const_cast<void*>(_boot_mapping.base())),
                        _boot_bytes);

                return true;
            }

            void release_surface(u32 handle) override {
                if (handle == 0)
                    return;

                for (u32 index = 0; index < max_surfaces; ++index) {
                    slot& entry = _slots[index];

                    if (!entry.active || entry.handle != handle)
                        continue;

                    (void) entry.mapping.release();
                    entry.region->release();

                    entry = {};

                    return;
                }
            }

            private:
            struct slot {
                bool             active = false;
                u32              handle = 0;
                mm::phys_region* region = nullptr;
                hw::mmio_mapping mapping{};
                surface_info     info{};
            };

            slot* free_slot() {
                for (u32 index = 0; index < max_surfaces; ++index) {
                    if (!_slots[index].active)
                        return &_slots[index];
                }

                return nullptr;
            }

            u32 next_handle() {
                return ++_handles;
            }

            boot::framebuffer_info _boot{};
            hw::mmio_mapping       _boot_mapping{};
            u64                    _boot_bytes = 0;
            slot                   _slots[max_surfaces]{};
            u32                    _handles = 0;
        };

        boot_linear_device& device_instance() {
            static boot_linear_device value;

            return value;
        }
    } // namespace

    device* probe_boot_linear(const boot::framebuffer_info& info) {
        if (!info.valid())
            return nullptr;

        device_instance().attach(info);

        return &device_instance();
    }
} // namespace astia::gfx::detail
