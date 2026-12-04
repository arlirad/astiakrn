#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/common.hpp>
#include <astia/optional.hpp>

namespace astia::gfx {
    enum class surface_usage : u32 {
        none            = 0,
        scanout         = 1u << 0,
        cpu_write       = 1u << 1,
        write_combining = 1u << 2,
        contiguous      = 1u << 3,
    };

    constexpr surface_usage operator|(surface_usage a, surface_usage b) {
        return static_cast<surface_usage>(static_cast<u32>(a) | static_cast<u32>(b));
    }

    constexpr bool has_usage(surface_usage value, surface_usage flag) {
        return (static_cast<u32>(value) & static_cast<u32>(flag)) != 0;
    }

    struct rect {
        u32 x      = 0;
        u32 y      = 0;
        u32 width  = 0;
        u32 height = 0;
    };

    /// Description of a surface the display driver should allocate.
    ///
    /// `height` is the total surface height in pixels.  A terminal ring asks
    /// for `ring_rows` text rows and sets `row_bytes` to the bytes of one text
    /// row; the driver then maps the GTT circularly so the display can pan
    /// through the ring without copying.  `ring_rows == 0` is a normal linear
    /// surface.
    struct surface_desc {
        u32                            width     = 0;
        u32                            height    = 0;
        u32                            pitch     = 0;
        u32                            ring_rows = 0;
        usz                            row_bytes = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;
        surface_usage usage = surface_usage::scanout | surface_usage::cpu_write |
                              surface_usage::write_combining;
    };

    struct surface_info {
        u32                            width     = 0;
        u32                            height    = 0;
        u32                            pitch     = 0;
        u32                            ring_rows = 0;
        usz                            row_bytes = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;
        u64                            physical    = 0;
        u64                            gpu_address = 0;
        usz                            size        = 0;
        volatile void*                 pixels      = nullptr;
    };

    class device;

    /// Owning handle for a driver-allocated surface.  Move-only: the
    /// destructor returns the surface to its device.
    class surface {
        public:
        surface() = default;
        surface(surface&& other) noexcept;
        surface& operator=(surface&& other) noexcept;
        ~surface();

        surface(const surface&)            = delete;
        surface& operator=(const surface&) = delete;

        const surface_info& info() const {
            return _info;
        }

        volatile void* pixels() const {
            return _info.pixels;
        }

        u32 handle() const {
            return _handle;
        }

        /// Copy a rectangle from another surface owned by the same device.
        /// The default device implementation is a CPU row copy; a GPU driver
        /// may override it with a blitter engine.
        bool blit(const surface& source, const rect& source_rect,
                  const rect& destination_rect);

        explicit operator bool() const {
            return _owner != nullptr;
        }

        private:
        friend class device;

        device*      _owner  = nullptr;
        u32          _handle = 0;
        surface_info _info{};
    };

    /// A display/GPU device.  The console only needs alloc/pan/flush; future
    /// blitter and memory-management entry points grow here.
    class device {
        public:
        virtual ~device() = default;

        virtual const char* name() const = 0;

        /// Allocate scanout-capable memory with a CPU write mapping.
        virtual optional<surface> alloc_surface(const surface_desc& desc) = 0;

        /// Cheap ring pan: move the source Y origin, never the surface base.
        virtual bool pan(u32 handle, u32 source_y) = 0;

        /// Full scanout origin change for non-ring flips.
        virtual bool scanout(u32 handle, u32 x, u32 y) = 0;

        /// Push write-combining stores before the display reads them.
        virtual bool flush() = 0;

        virtual bool wait_vblank(u32 /*timeout_us*/ = 0) {
            return true;
        }

        /// Copy a rectangle between two surfaces.  The default is a CPU row
        /// copy through the surface mappings; a GPU driver may override it.
        virtual bool blit(surface& destination, const surface& source,
                          const rect& source_rect, const rect& destination_rect);

        /// Return the surface to the device.  Called by ~surface().
        virtual void release_surface(u32 handle) = 0;

        protected:
        surface make_surface(u32 handle, const surface_info& info) {
            surface result;

            result._owner  = this;
            result._handle = handle;
            result._info   = info;

            return result;
        }
    };

    /// The display device the console should use.  Set by bringup().
    device* primary();

    /// Fallback device used when the primary cannot allocate a surface.
    device* fallback();

    /// Probe the boot framebuffer's device and publish primary()/fallback().
    /// On Intel this is the i915 display driver; otherwise a linear aperture
    /// framebuffer so the console still works.
    bool bringup(const boot::framebuffer_info& info);
} // namespace astia::gfx
