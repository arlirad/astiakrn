#include "amdgpu/internal.hpp"
#include "i915/internal.hpp"
#include "internal.hpp"

namespace astia::gfx {
    namespace {
        device* g_primary  = nullptr;
        device* g_fallback = nullptr;
    } // namespace

    surface::surface(surface&& other) noexcept
        : _owner(other._owner), _handle(other._handle), _info(other._info) {
        other._owner  = nullptr;
        other._handle = 0;
        other._info   = {};
    }

    surface& surface::operator=(surface&& other) noexcept {
        if (this != &other) {
            if (_owner != nullptr)
                _owner->release_surface(_handle);

            _owner        = other._owner;
            _handle       = other._handle;
            _info         = other._info;
            other._owner  = nullptr;
            other._handle = 0;
            other._info   = {};
        }

        return *this;
    }

    surface::~surface() {
        if (_owner != nullptr)
            _owner->release_surface(_handle);
    }

    scanout::scanout(scanout&& other) noexcept
        : _device(other._device), _target(static_cast<surface&&>(other._target)),
          _canvas(other._canvas), _ring_rows(other._ring_rows),
          _row_bytes(other._row_bytes) {
        other._device    = nullptr;
        other._ring_rows = 0;
        other._row_bytes = 0;
    }

    scanout& scanout::operator=(scanout&& other) noexcept {
        if (this != &other) {
            _device    = other._device;
            _target    = static_cast<surface&&>(other._target);
            _canvas    = other._canvas;
            _ring_rows = other._ring_rows;
            _row_bytes = other._row_bytes;

            other._device    = nullptr;
            other._ring_rows = 0;
            other._row_bytes = 0;
        }

        return *this;
    }

    bool scanout::pan_bytes(usz offset) {
        if (_device == nullptr || _ring_rows == 0 || _canvas.pitch == 0 ||
            offset % _canvas.pitch != 0)
            return false;

        return _device->pan(_target.handle(), static_cast<u32>(offset / _canvas.pitch));
    }

    bool scanout::present(const rect&) {
        return flush();
    }

    bool scanout::wait_vblank(u32 timeout_us) {
        return _device != nullptr && _device->wait_vblank(timeout_us);
    }

    bool scanout::flush() {
        return _device != nullptr && _device->flush();
    }

    namespace {
        u32 bytes_per_pixel(boot::framebuffer_pixel_format format) {
            return format == boot::framebuffer_pixel_format::rgb888 ||
                           format == boot::framebuffer_pixel_format::bgr888
                       ? 3
                       : 4;
        }
    } // namespace

    bool surface::blit(const surface& source, const rect& source_rect,
                       const rect& destination_rect) {
        if (_owner == nullptr)
            return false;

        return _owner->blit(*this, source, source_rect, destination_rect);
    }

    bool device::blit(surface& destination, const surface& source,
                      const rect& source_rect, const rect& destination_rect) {
        if (destination._owner != this || source._owner != this)
            return false;

        const surface_info& source_info      = source._info;
        const surface_info& destination_info = destination._info;

        if (source_info.format != destination_info.format || source_rect.width == 0 ||
            source_rect.height == 0 || source_rect.width != destination_rect.width ||
            source_rect.height != destination_rect.height)
            return false;

        if (static_cast<u64>(source_rect.x) + source_rect.width > source_info.width ||
            static_cast<u64>(source_rect.y) + source_rect.height > source_info.height ||
            static_cast<u64>(destination_rect.x) + destination_rect.width >
                destination_info.width ||
            static_cast<u64>(destination_rect.y) + destination_rect.height >
                destination_info.height)
            return false;

        const u32 bpp       = bytes_per_pixel(source_info.format);
        const usz row_bytes = static_cast<usz>(source_rect.width) * bpp;

        for (u32 row = 0; row < source_rect.height; ++row) {
            const auto* source_row =
                static_cast<const volatile u8*>(source._info.pixels) +
                static_cast<usz>(source_rect.y + row) * source_info.pitch +
                static_cast<usz>(source_rect.x) * bpp;
            auto* destination_row =
                static_cast<volatile u8*>(destination._info.pixels) +
                static_cast<usz>(destination_rect.y + row) * destination_info.pitch +
                static_cast<usz>(destination_rect.x) * bpp;

            (void) __builtin_memmove(const_cast<u8*>(destination_row),
                                     const_cast<const u8*>(source_row), row_bytes);
        }

        return flush();
    }

    namespace {
        boot_flush_hook g_boot_flush          = nullptr;
        void*           g_boot_flush_context = nullptr;
    } // namespace

    void set_boot_flush_hook(boot_flush_hook hook, void* context) {
        g_boot_flush         = hook;
        g_boot_flush_context = context;
    }

    namespace detail {
        void boot_flush(u64 address, u64 length) {
            if (g_boot_flush != nullptr)
                g_boot_flush(g_boot_flush_context, address, length);
        }
    } // namespace detail

    device* primary() {
        return g_primary;
    }

    device* fallback() {
        return g_fallback;
    }

    bool bringup(const boot::framebuffer_info& info) {
        if (g_primary != nullptr)
            return true;

        if (!info.valid())
            return false;

        g_primary = detail::probe_i915(info);
        if (g_primary == nullptr)
            g_primary = detail::probe_amdgpu(info);

        g_fallback = detail::probe_boot(info);

        if (g_primary == nullptr)
            g_primary = g_fallback;

        return g_primary != nullptr;
    }
} // namespace astia::gfx
