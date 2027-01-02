#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/di/context.hpp>
#include <astia/error.hpp>
#include <astia/hw/mmio.hpp>
#include <astia/hw/pci.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame/allocator.hpp>

// Hardware-layer implementation.
namespace astia::hw {
    namespace {
        using logs = astia::log::context<"hw">::child<"mmio">;

        core::spinlock mmio_lock;

        constexpr mm::mapping_flags neutral_flags(arch::page_flags flags) {
            return mm::mapping_flags_from_bits(static_cast<u64>(flags));
        }

        /// The window allocator, configured from the arch layout on first use.
        /// Callers hold `mmio_lock`.
        mmio_window_allocator& window_locked() {
            mmio_window_allocator& window =
                *di::current().resolve<mmio_window_allocator>();

            if (!window.configured()) {
                const arch::mmio_window_bounds bounds = arch::mmio_window();

                const u64 span = bounds.limit - bounds.base;

                // The upper half is reserved for cacheable RAM windows. MMIO
                // keeps the lower half so the two VA allocators cannot overlap.
                window.configure(bounds.base, bounds.base + span / 2);
            }

            return window;
        }
    } // namespace

    mmio_mapping::~mmio_mapping() {
        release();
    }

    mmio_mapping::mmio_mapping(mmio_mapping&& other) noexcept
        : physical_(other.physical_), mapped_base_(other.mapped_base_),
          virtual_base_(other.virtual_base_), offset_(other.offset_),
          mapped_bytes_(other.mapped_bytes_), length_(other.length_), kind_(other.kind_) {
        other.physical_     = 0;
        other.mapped_base_  = 0;
        other.virtual_base_ = 0;
        other.offset_       = 0;
        other.mapped_bytes_ = 0;
        other.length_       = 0;
        other.kind_         = mapping_kind::none;
    }

    mmio_mapping& mmio_mapping::operator=(mmio_mapping&& other) noexcept {
        if (this != &other) {
            release();

            physical_           = other.physical_;
            mapped_base_        = other.mapped_base_;
            virtual_base_       = other.virtual_base_;
            offset_             = other.offset_;
            mapped_bytes_       = other.mapped_bytes_;
            length_             = other.length_;
            kind_               = other.kind_;
            other.physical_     = 0;
            other.mapped_base_  = 0;
            other.virtual_base_ = 0;
            other.offset_       = 0;
            other.mapped_bytes_ = 0;
            other.length_       = 0;
            other.kind_         = mapping_kind::none;
        }

        return *this;
    }

    optional<mmio_mapping> mmio_mapping::map(u64 physical, usz length) {
        return map_with_flags(physical, length,
                              neutral_flags(arch::mmio_device_page_flags()));
    }

    optional<mmio_mapping> mmio_mapping::map_framebuffer(u64 physical, usz length) {
        const mm::mapping_flags flags =
            neutral_flags(arch::write_combining_supported()
                              ? arch::framebuffer_page_flags()
                              : arch::mmio_device_page_flags());

        return map_with_flags(physical, length, flags);
    }

    optional<mmio_mapping> mmio_mapping::map_framebuffer_cached(u64 physical,
                                                                usz length) {
        const mm::mapping_flags flags = mm::mapping_flags::present |
                                        mm::mapping_flags::writable |
                                        mm::mapping_flags::no_execute;

        return map_with_flags(physical, length, flags);
    }

    optional<mmio_mapping> mmio_mapping::map_write_combining(u64 physical, usz length) {
        const mm::mapping_flags flags =
            neutral_flags(arch::write_combining_supported()
                              ? arch::framebuffer_page_flags()
                              : arch::mmio_device_page_flags());

        return map_with_flags(physical, length, flags);
    }

    optional<mmio_mapping> mmio_mapping::map_with_flags(u64 physical, usz length,
                                                        mm::mapping_flags leaf_flags) {
        if (length == 0 || physical == mm::allocator::invalid_frame ||
            physical > ~u64{0} - static_cast<u64>(length))
            return error_t::einval;

        const u64 offset = physical & mm::page_mask;
        const u64 base   = physical - offset;
        const u64 span   = offset + static_cast<u64>(length);

        if (span < offset || span > ~u64{0} - mm::page_mask)
            return error_t::erange;

        const u64 mapped_bytes = align_up(span, static_cast<u64>(mm::page_size));

        if (mapped_bytes > static_cast<u64>(~usz{0}))
            return error_t::erange;

        auto space = mm::address_space::kernel();
        if (!space.valid())
            return error_t::enosys;

        mmio_mapping                   result;
        arch::interrupt_spinlock_guard guard(mmio_lock);

        const arch::mmio_conflict_status borrow =
            arch::mmio_conflict_status_of(base, mapped_bytes);

        // out_of_range only means the range is outside the direct map: the
        // generic window below is the right place for it.  The statuses that
        // are real conflicts are an existing owner or an alias.
        if (borrow == arch::mmio_conflict_status::pci_owned ||
            borrow == arch::mmio_conflict_status::generic_owned ||
            borrow == arch::mmio_conflict_status::aliased) {
            logs::error("MMIO range refused: phys=%llx bytes=%llu status=%d",
                        static_cast<unsigned long long>(base),
                        static_cast<unsigned long long>(mapped_bytes),
                        static_cast<int>(borrow));

            return error_t::ebusy;
        }

        const auto window_range = window_locked().allocate(mapped_bytes);
        if (!window_range) {
            logs::error("MMIO window exhausted: bytes=%llu",
                        static_cast<unsigned long long>(mapped_bytes));

            return window_range.error;
        }

        const u64 virtual_base = window_range.value;

        const arch::mmio_reserve_result reservation =
            arch::mmio_reserve_generic(base, mapped_bytes, virtual_base);

        if (reservation == arch::mmio_reserve_result::busy) {
            logs::error("MMIO reserve busy: phys=%llx bytes=%llu va=%llx",
                        static_cast<unsigned long long>(base),
                        static_cast<unsigned long long>(mapped_bytes),
                        static_cast<unsigned long long>(virtual_base));

            (void) window_locked().release(virtual_base, mapped_bytes);

            return error_t::ebusy;
        }

        if (reservation == arch::mmio_reserve_result::full) {
            (void) window_locked().release(virtual_base, mapped_bytes);

            return error_t::enomem;
        }

        if (reservation == arch::mmio_reserve_result::invalid) {
            (void) window_locked().release(virtual_base, mapped_bytes);

            return error_t::erange;
        }

        for (u64 page = 0; page < mapped_bytes; page += mm::page_size) {
            if (!space.map(virtual_base + page, base + page, 1, leaf_flags)) {
                logs::error("MMIO map failed: va=%llx phys=%llx",
                            static_cast<unsigned long long>(virtual_base + page),
                            static_cast<unsigned long long>(base + page));

                for (u64 done = 0; done < page; done += mm::page_size) {
                    (void) space.unmap(virtual_base + done);
                }

                if (arch::mmio_release_generic(virtual_base, mapped_bytes))
                    (void) window_locked().release(virtual_base, mapped_bytes);

                return error_t::enomem;
            }
        }

        result.physical_     = physical;
        result.mapped_base_  = base;
        result.virtual_base_ = virtual_base;
        result.offset_       = static_cast<usz>(offset);
        result.mapped_bytes_ = static_cast<usz>(mapped_bytes);
        result.length_       = length;
        result.kind_         = mapping_kind::generic;

        return static_cast<mmio_mapping&&>(result);
    }

    optional<mmio_mapping> mmio_mapping::map_pci(u64 physical, usz length,
                                                 bool prefetchable) {
        if (length == 0 || physical == mm::allocator::invalid_frame ||
            physical > ~u64{0} - static_cast<u64>(length))
            return error_t::einval;

        const u64 offset = physical & mm::page_mask;
        const u64 span   = offset + static_cast<u64>(length);

        if (span < offset || span > ~u64{0} - mm::page_mask)
            return error_t::erange;

        const u64 mapped_bytes = align_up(span, static_cast<u64>(mm::page_size));

        if (mapped_bytes > static_cast<u64>(~usz{0}))
            return error_t::erange;

        u64 virtual_address = 0;

        arch::pci_mmio_mapping mapping{};

        if (!arch::pci_mmio_map(physical, static_cast<u64>(length), prefetchable,
                                mapping))
            return error_t::ebusy;

        // The mapper may place the BAR anywhere (a high BAR does not live at
        // kernel_base + phys), but the addresses it reports must agree.
        if (mapping.virtual_address == 0 || mapping.mapped_base == 0 ||
            (mapping.virtual_address & mm::page_mask) != offset ||
            mapping.mapped_base > mapping.virtual_address) {
            if (mapping.virtual_address != 0 && mapping.size != 0)
                arch::pci_mmio_unmap(mapping.virtual_address, mapping.size);

            return error_t::erange;
        }

        virtual_address = mapping.virtual_address;

        mmio_mapping result;

        result.physical_     = physical;
        result.mapped_base_  = mapping.mapped_base;
        result.virtual_base_ = virtual_address - offset;
        result.offset_       = static_cast<usz>(offset);
        result.mapped_bytes_ = static_cast<usz>(mapped_bytes);
        result.length_       = length;
        result.kind_         = mapping_kind::pci;

        return static_cast<mmio_mapping&&>(result);
    }

    bool mmio_mapping::release() {
        if (mapped_base_ == 0)
            return true;

        bool released = true;

        if (kind_ == mapping_kind::pci) {
            arch::pci_mmio_unmap(virtual_base_ + offset_, length_);
        }
        else if (kind_ == mapping_kind::generic) {
            auto                            space = mm::address_space::kernel();
            arch::interrupt_spinlock_guard guard(mmio_lock);

            if (space.valid()) {
                for (usz page = 0; page < mapped_bytes_; page += mm::page_size) {
                    (void) space.unmap(virtual_base_ + page);
                }
            }

            released = arch::mmio_release_generic(virtual_base_, mapped_bytes_);

            // Recycle the virtual range only when the arch ownership table
            // dropped the matching reservation. A refused release keeps the
            // range allocated so a still-referenced mapping cannot be handed
            // out twice.
            if (released)
                (void) window_locked().release(virtual_base_, mapped_bytes_);
        }

        if (!released)
            return false;

        physical_     = 0;
        mapped_base_  = 0;
        virtual_base_ = 0;
        offset_       = 0;
        mapped_bytes_ = 0;
        length_       = 0;
        kind_         = mapping_kind::none;

        return true;
    }

    optional<mmio_mapping> pci_bar::map() const {
        if (io)
            return error_t::einval;

        return mmio_mapping::map_pci(address, static_cast<usz>(size), prefetchable);
    }
} // namespace astia::hw
