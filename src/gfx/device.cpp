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

        g_primary  = detail::probe_i915(info);
        g_fallback = detail::probe_boot(info);

        if (g_primary == nullptr)
            g_primary = g_fallback;

        return g_primary != nullptr;
    }
} // namespace astia::gfx
