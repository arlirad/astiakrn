#pragma once

#include <astia/arch/mmio.hpp>
#include <astia/common.hpp>
#include <astia/hw/mmio_window.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/mapped_range.hpp>
#include <astia/optional.hpp>

namespace astia::hw {
    class mmio_mapping {
        public:
        mmio_mapping() = default;
        ~mmio_mapping();
        mmio_mapping(const mmio_mapping&)            = delete;
        mmio_mapping& operator=(const mmio_mapping&) = delete;
        mmio_mapping(mmio_mapping&& other) noexcept;
        mmio_mapping& operator=(mmio_mapping&& other) noexcept;

        static optional<mmio_mapping> map(u64 physical, usz length);
        /// Map a linear framebuffer with write-combining memory when the CPU
        /// supports it; otherwise fall back to the strict device mapping.
        static optional<mmio_mapping> map_framebuffer(u64 physical, usz length);
        /// Map a linear framebuffer as normal cached memory for platforms
        /// whose direct map is cached; the owner cleans the cache before the
        /// display engine reads the buffer.
        static optional<mmio_mapping> map_framebuffer_cached(u64 physical, usz length);
        /// Force a fresh write-combining alias even when the physical range is
        /// already direct-mapped. Used for the GTT write-back framebuffer.
        static optional<mmio_mapping> map_write_combining(u64 physical, usz length);
        static optional<mmio_mapping> map_pci(u64 physical, usz length,
                                              bool prefetchable);

        bool valid() const {
            return mapped_base_ != 0;
        }

        volatile void* base() const {
            return reinterpret_cast<volatile void*>(virtual_base_ + offset_);
        }

        u64 physical() const {
            return physical_;
        }

        /// The mapping as one value: virt for CPU access, phys for a device
        /// register or descriptor.
        mm::mapped_range range() const {
            return {reinterpret_cast<void*>(virtual_base_ + offset_), physical_, length_};
        }

        usz length() const {
            return length_;
        }

        /// Tear the mapping down and return its virtual range to the generic
        /// MMIO window. Idempotent: a released (or default-constructed)
        /// mapping returns true and has no effect. Returns false only when the
        /// arch ownership table refused the release, in which case the
        /// mapping stays intact for a retry and its range is not recycled.
        bool release();

        private:
        static optional<mmio_mapping> map_with_flags(u64 physical, usz length,
                                                     mm::mapping_flags leaf_flags);

        enum class mapping_kind : u8 {
            none,
            generic,
            pci,
        };

        u64          physical_     = 0;
        u64          mapped_base_  = 0;
        u64          virtual_base_ = 0;
        usz          offset_       = 0;
        usz          mapped_bytes_ = 0;
        usz          length_       = 0;
        mapping_kind kind_         = mapping_kind::none;
    };

} // namespace astia::hw
