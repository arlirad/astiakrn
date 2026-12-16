#pragma once

#include <astia/common.hpp>

namespace astia::intel8265 {
    /// The hardware services the transport needs.  The kernel adapter maps
    /// BAR0 and the arch timer onto this; host tests provide a fake device.
    class platform {
        public:
        virtual ~platform() = default;

        virtual u32  read32(u32 offset)             = 0;
        virtual void write32(u32 offset, u32 value) = 0;
        virtual void udelay(u32 microseconds)       = 0;
    };
} // namespace astia::intel8265
