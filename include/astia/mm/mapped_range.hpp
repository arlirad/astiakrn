#pragma once

#include <astia/common.hpp>

namespace astia::mm {
    /// One kernel-visible range and the physical address behind it.
    ///
    /// CPU code must use `virt`; a device descriptor or register must use
    /// `phys`.  Keeping the pair in one value makes that direction explicit
    /// at the call site instead of juggling two loose integers.
    struct mapped_range {
        void* virt  = nullptr;
        u64   phys  = 0;
        usz   bytes = 0;

        bool valid() const {
            return virt != nullptr;
        }

        template <typename T>
        T* as() const {
            return static_cast<T*>(virt);
        }
    };
} // namespace astia::mm
