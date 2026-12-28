#pragma once

#include <astia/common.hpp>

namespace astia::mm {
    /// Owns a cacheable kernel virtual mapping of physical pages.
    ///
    /// The mapping is stable until release(), so it can be retained by an
    /// asynchronous operation while the submitting process changes its user
    /// mappings. reserve() and install() are task-context operations;
    /// release() unmaps the leaves and may therefore perform a TLB shootdown.
    class kernel_mapping final {
        public:
        kernel_mapping() = default;
        ~kernel_mapping();

        kernel_mapping(const kernel_mapping&)            = delete;
        kernel_mapping& operator=(const kernel_mapping&) = delete;
        kernel_mapping(kernel_mapping&& other) noexcept;
        kernel_mapping& operator=(kernel_mapping&& other) noexcept;

        bool reserve(usz pages);
        bool install(usz index, paddr_t physical);
        bool map(paddr_t physical, usz bytes);
        void release();

        void* address(usz index = 0) const;
        void* mapped_address() const;

        bool valid() const {
            return _base != 0;
        }

        usz pages() const {
            return _pages;
        }

        void swap(kernel_mapping& other) noexcept;

        private:
        u64 _base      = 0;
        usz _pages     = 0;
        usz _mapped    = 0;
        u64 _offset    = 0;
        u8* _installed = nullptr;
    };
} // namespace astia::mm
