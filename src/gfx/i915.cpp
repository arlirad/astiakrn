#include <astia/arch/framebuffer.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame_allocator.hpp>

#include "internal.hpp"

namespace astia::gfx {
    namespace {
        constexpr usz page_bytes = 4096;

        class i915_display final : public device {
            public:
            bool initialize(const boot::framebuffer_info& info) {
                if (!info.valid() || !arch::framebuffer_is_intel())
                    return false;

                _aperture     = info.physical_address;
                _visible_size = static_cast<usz>(info.pitch) * info.height;
                _pitch        = info.pitch;
                _width        = info.width;
                _height       = info.height;
                _format       = info.pixel_format;

                return _visible_size != 0;
            }

            const char* name() const override {
                return "i915-display";
            }

            optional<surface> alloc_surface(const surface_desc& desc) override {
                if (desc.width == 0 || desc.height == 0 || _pitch == 0)
                    return error_t::einval;

                arch::framebuffer_writeback writeback{};

                if (!arch::map_framebuffer_writeback(_aperture, _visible_size,
                                                     desc.ring_rows, desc.row_bytes,
                                                     _pitch, writeback))
                    return error_t::eio;

                record* slot = free_record();

                if (slot == nullptr) {
                    const usz pages = (writeback.size + page_bytes - 1) / page_bytes;

                    if (writeback.physical != 0)
                        mm::kernel_frames().release(writeback.physical, pages);

                    return error_t::enospc;
                }

                // The plane register window must outlive every surface; the
                // surface only owns the scanout mapping.
                _scanout_mapping =
                    static_cast<hw::mmio_mapping&&>(writeback.scanout_mapping);

                slot->used        = true;
                slot->handle      = allocate_handle();
                slot->writeback   = static_cast<arch::framebuffer_writeback&&>(writeback);
                slot->info        = surface_info{};
                slot->info.width  = desc.width;
                slot->info.height = desc.height;
                slot->info.pitch  = _pitch;
                slot->info.ring_rows = slot->writeback.ring_rows;
                slot->info.row_bytes = desc.row_bytes;
                slot->info.format    = desc.format;
                slot->info.physical  = slot->writeback.physical;
                slot->info.size      = slot->writeback.size;
                slot->info.pixels    = slot->writeback.pixels;

                astia::log::info("gfx: i915 surface %ux%u ring=%u", desc.width,
                                 desc.height, slot->info.ring_rows);

                return make_surface(slot->handle, slot->info);
            }

            bool pan(u32 handle, u32 source_y) override {
                record* slot = find_record(handle);

                if (slot == nullptr || slot->info.ring_rows == 0)
                    return false;

                const usz offset = static_cast<usz>(source_y) * slot->info.pitch;

                return arch::set_framebuffer_scanout(offset);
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

                const usz pages = (slot->info.size + page_bytes - 1) / page_bytes;

                if (slot->info.physical != 0)
                    mm::kernel_frames().release(slot->info.physical, pages);

                slot->writeback = {};
                slot->info      = {};
                slot->used      = false;
                slot->handle    = 0;
            }

            private:
            struct record {
                bool                        used   = false;
                u32                         handle = 0;
                arch::framebuffer_writeback writeback{};
                surface_info                info{};
            };

            static constexpr u32 max_surfaces = 4;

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

            record                         _records[max_surfaces]{};
            u32                            _next_handle = 1;
            hw::mmio_mapping               _scanout_mapping{};
            u64                            _aperture     = 0;
            usz                            _visible_size = 0;
            u32                            _pitch        = 0;
            u32                            _width        = 0;
            u32                            _height       = 0;
            boot::framebuffer_pixel_format _format =
                boot::framebuffer_pixel_format::bgrx8888;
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

                info.width     = _width;
                info.height    = _height;
                info.pitch     = _pitch;
                info.ring_rows = 0;
                info.row_bytes = 0;
                info.format    = _format;
                info.physical  = _physical;
                info.size      = _size;
                info.pixels    = _pixels;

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
    } // namespace

    namespace {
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
