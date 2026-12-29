#pragma once

#include <astia/common.hpp>
#include <astia/mm/kernel_mapping.hpp>

namespace astia::mm {
    /// Scoped virtual access to arbitrary physical pages.
    ///
    /// The window owns its virtual range and its physical mappings. A caller
    /// may reserve several slots, remap them while walking a hierarchy, and
    /// use the returned pointers until the window leaves scope or remaps that
    /// slot.
    class phys_window final {
        public:
        phys_window()  = default;
        ~phys_window() = default;

        phys_window(const phys_window&)            = delete;
        phys_window& operator=(const phys_window&) = delete;
        phys_window(phys_window&&)                 = default;
        phys_window& operator=(phys_window&&)      = default;

        bool reserve(usz pages) {
            return _mapping.reserve(pages);
        }

        bool map(usz index, paddr_t physical, mapping_flags flags = default_flags) {
            return _mapping.remap_exclusive(index, physical, flags);
        }

        bool map(paddr_t physical, usz bytes, mapping_flags flags = default_flags) {
            return _mapping.map_exclusive(physical, bytes, flags);
        }

        bool remap(usz index, paddr_t physical, mapping_flags flags = default_flags) {
            return _mapping.remap_exclusive(index, physical, flags);
        }

        void release() {
            _mapping.release();
        }

        void* address(usz index = 0) const {
            return _mapping.address(index);
        }

        void* mapped_address() const {
            return _mapping.mapped_address();
        }

        bool valid() const {
            return _mapping.valid();
        }

        usz pages() const {
            return _mapping.pages();
        }

        static constexpr mapping_flags default_flags = mapping_flags::present |
                                                       mapping_flags::writable |
                                                       mapping_flags::no_execute;

        private:
        kernel_mapping _mapping;
    };
} // namespace astia::mm
