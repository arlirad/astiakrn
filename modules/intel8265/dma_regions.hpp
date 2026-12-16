#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::intel8265 {
    /// Fixed DMA regions owned by a driver component.  Slots are allocated
    /// on first use and stay valid for the lifetime of the provider.
    class dma_regions {
        public:
        virtual ~dma_regions() = default;

        virtual bool region(usz slot, usz bytes, span<u8>& host, u64& device) = 0;
    };
} // namespace astia::intel8265
