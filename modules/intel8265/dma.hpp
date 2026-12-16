#pragma once

#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/heap.hpp>

#include "dma_regions.hpp"
#include "firmware_loader.hpp"

namespace astia::intel8265 {
    /// Contiguous, kernel-mapped DMA memory for the firmware chunks.
    class kernel_dma_allocator final : public dma_allocator {
        public:
        bool allocate(usz bytes, span<u8>& host, u64& device) override {
            const usz pages =
                (bytes + astia::mm::heap::page_bytes - 1) / astia::mm::heap::page_bytes;

            if (!_buffer.allocate(pages, true))
                return false;

            host   = span<u8>(static_cast<u8*>(_buffer.data()), bytes);
            device = _buffer.physical();

            return true;
        }

        void release() override {
            _buffer.release();
        }

        private:
        astia::mm::dma_buffer _buffer;
    };

    /// One contiguous allocation per RX region, kept for the driver lifetime.
    class kernel_dma_regions final : public dma_regions {
        public:
        bool region(usz slot, usz bytes, span<u8>& host, u64& device) override {
            if (slot >= region_max)
                return false;

            astia::mm::dma_buffer& buffer = _regions[slot];

            if (!buffer) {
                const usz pages = (bytes + astia::mm::heap::page_bytes - 1) /
                                  astia::mm::heap::page_bytes;

                if (!buffer.allocate(pages, true))
                    return false;
            }

            host   = span<u8>(static_cast<u8*>(buffer.data()), bytes);
            device = buffer.physical();

            return true;
        }

        void release() {
            for (astia::mm::dma_buffer& region : _regions) {
                (void) region.release();
            }
        }

        private:
        static constexpr usz region_max = 8;

        astia::mm::dma_buffer _regions[region_max];
    };
} // namespace astia::intel8265
