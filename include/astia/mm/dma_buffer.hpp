#pragma once

#include <astia/common.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/mm/mapped_range.hpp>

namespace astia::mm {
    /// Owns a contiguous, kernel-mapped DMA allocation.
    ///
    /// A buffer is move-only.  The physical address and kernel mapping remain
    /// valid until the owner is destroyed or reset; callers must not retain
    /// either value after that point.
    class dma_buffer final {
        public:
        dma_buffer()                             = default;
        dma_buffer(const dma_buffer&)            = delete;
        dma_buffer& operator=(const dma_buffer&) = delete;
        dma_buffer(dma_buffer&& other) noexcept;
        dma_buffer& operator=(dma_buffer&& other) noexcept;
        ~dma_buffer();

        static constexpr u64 no_physical_limit = ~u64{0};

        /// Allocate below `physical_limit`: the first byte past the returned
        /// range is at or below the limit. Controllers that only decode a
        /// narrow DMA address must pass their limit here instead of relying
        /// on the allocator to hand out low memory by accident.
        bool allocate(usz pages = 1, bool zero = true,
                      u64 physical_limit = no_physical_limit);
        void release();
        void abandon();

        explicit operator bool() const {
            return _address != nullptr;
        }

        u64 physical() const {
            return _physical;
        }

        /// The kernel address and the physical address as one value: CPU
        /// code uses virt, device descriptors use phys.
        mapped_range range() const {
            return {_address, _physical, _pages * page_size};
        }

        void* data() const {
            return _address;
        }

        usz pages() const {
            return _pages;
        }

        template <typename T>
        T* as() const {
            return static_cast<T*>(_address);
        }

        void swap(dma_buffer& other) noexcept;

        private:
        kernel_mapping _mapping;
        u64            _physical = 0;
        void*          _address  = nullptr;
        usz            _pages    = 0;
    };
} // namespace astia::mm
