#pragma once

#include <astia/arch/page_flags.hpp>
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

        bool map(usz index, paddr_t physical, arch::page_flags flags = default_flags) {
            return _mapping.remap(index, physical, local_flags(flags));
        }

        bool map(paddr_t physical, usz bytes, arch::page_flags flags = default_flags) {
            return _mapping.map(physical, bytes, local_flags(flags));
        }

        bool remap(usz index, paddr_t physical, arch::page_flags flags = default_flags) {
            return _mapping.remap(index, physical, local_flags(flags));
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

        static constexpr arch::page_flags default_flags = arch::page_flags::present |
                                                          arch::page_flags::writable |
                                                          arch::page_flags::no_execute;

        private:
        static constexpr arch::page_flags local_flags(arch::page_flags flags) {
            const u64 value = static_cast<u64>(flags);

            return static_cast<arch::page_flags>(
                (value & ~static_cast<u64>(arch::page_flags::global)) |
                static_cast<u64>(arch::page_flags::local));
        }

        kernel_mapping _mapping;
    };
} // namespace astia::mm
