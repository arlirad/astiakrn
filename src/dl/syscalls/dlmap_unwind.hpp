#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::dl::syscalls::detail {
    /// Holds the binding `dlmap` installed until the result structure has
    /// been published.  The destructor is the catch-all for any exit that
    /// forgets to release it.
    template <typename Unmap>
    class mapping_guard {
        public:
        mapping_guard(u64 base, Unmap unmap) : _base(base), _unmap(unmap) {}

        mapping_guard(const mapping_guard&)            = delete;
        mapping_guard& operator=(const mapping_guard&) = delete;

        ~mapping_guard() {
            unwind();
        }

        void dismiss() {
            _armed = false;
        }

        bool unwind() {
            if (!_armed)
                return true;

            _armed = false;

            return _unmap(_base);
        }

        private:
        u64   _base;
        Unmap _unmap;
        bool  _armed = true;
    };

    /// Copy the result out after `map` installed the image.  A copy failure
    /// releases the binding before returning, so the caller never has to know
    /// the base of a mapping it could not report.
    template <typename CopyOut, typename Unmap>
    bool copy_info_or_unmap(span<u8> destination, const void* source, u64 base,
                            CopyOut copy_out, Unmap unmap) {
        mapping_guard<Unmap> guard(base, unmap);

        if (!copy_out(destination, source))
            return false;

        guard.dismiss();

        return true;
    }
} // namespace astia::dl::syscalls::detail
