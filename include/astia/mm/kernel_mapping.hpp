#pragma once

#include <astia/mm/address_space.hpp>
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
        /// Install a previously empty slot.
        bool install(usz index, paddr_t physical,
                     mapping_flags flags = mapping_flags::present |
                                           mapping_flags::writable |
                                           mapping_flags::global |
                                           mapping_flags::no_execute);
        /// Replace the physical frame behind an installed or empty slot.
        bool remap(usz index, paddr_t physical,
                   mapping_flags flags = mapping_flags::present |
                                         mapping_flags::writable |
                                         mapping_flags::no_execute);
        bool remap_exclusive(usz index, paddr_t physical,
                            mapping_flags flags = mapping_flags::present |
                                                  mapping_flags::writable |
                                                  mapping_flags::no_execute);
        bool map(paddr_t physical, usz bytes,
                 mapping_flags flags = mapping_flags::present |
                                       mapping_flags::writable |
                                       mapping_flags::global |
                                       mapping_flags::no_execute);
        bool map_exclusive(paddr_t physical, usz bytes,
                          mapping_flags flags = mapping_flags::present |
                                                mapping_flags::writable |
                                                mapping_flags::no_execute);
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
        bool map_impl(paddr_t physical, usz bytes, mapping_flags flags, bool exclusive);

        u64 _base      = 0;
        usz _pages     = 0;
        usz _mapped    = 0;
        u64 _offset    = 0;
        u8* _installed = nullptr;
    };
} // namespace astia::mm
