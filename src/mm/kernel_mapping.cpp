#include <astia/mm/kernel_mapping.hpp>

#if defined(ASTIA_MIPS_ALLEGREX)
// Allegrex has no TLB, so a kernel view of physical memory can only be its
// KSEG0 alias: a mapping is contiguous only when the pages are. User backing
// frames are resolved through the swap pager first, because while the owner
// is resident its bytes live in the user window, not in the frame. That makes
// a mapping valid only until the next switch to another user map. Every
// caller today holds one within a synchronous submit(), and the PSP kernel
// isn't preempted, so none outlives it.
#include "../arch/mips/nommu.hpp"

namespace astia::mm {
    namespace {
        constexpr u64 kseg0 = 0x80000000ull;

        u64 live_alias(paddr_t physical) {
            return kseg0 + arch::mips::nommu_live_physical(physical);
        }
    } // namespace

    kernel_mapping::~kernel_mapping() {
        release();
    }

    kernel_mapping::kernel_mapping(kernel_mapping&& other) noexcept
        : _base(other._base), _pages(other._pages), _mapped(other._mapped),
          _offset(other._offset), _installed(nullptr) {
        other._base   = 0;
        other._pages  = 0;
        other._mapped = 0;
        other._offset = 0;
    }

    kernel_mapping& kernel_mapping::operator=(kernel_mapping&& other) noexcept {
        if (this != &other) {
            _base         = other._base;
            _pages        = other._pages;
            _mapped       = other._mapped;
            _offset       = other._offset;
            other._base   = 0;
            other._pages  = 0;
            other._mapped = 0;
            other._offset = 0;
        }

        return *this;
    }

    bool kernel_mapping::reserve(usz pages) {
        release();

        if (pages == 0)
            return false;

        // A placeholder until install(0) knows the alias; valid() must hold
        // between reserve() and install().
        _base   = 1;
        _pages  = pages;
        _mapped = 0;
        _offset = 0;

        return true;
    }

    bool kernel_mapping::install(usz index, paddr_t physical, mapping_flags) {
        if (_base == 0 || index >= _pages || (physical & page_mask) != 0)
            return false;

        const u64 alias = live_alias(physical);

        if (index == 0)
            _base = alias;
        else if (_mapped == 0 || alias != _base + static_cast<u64>(index) * page_size)
            return false;

        if (index == _mapped)
            ++_mapped;

        return true;
    }

    bool kernel_mapping::remap(usz index, paddr_t physical, mapping_flags flags) {
        if (_base == 0 || index >= _pages || (physical & page_mask) != 0)
            return false;

        if (index == 0 && _pages == 1) {
            _base   = live_alias(physical);
            _mapped = 1;

            return true;
        }

        return install(index, physical, flags);
    }

    bool kernel_mapping::remap_exclusive(usz index, paddr_t physical,
                                         mapping_flags flags) {
        return remap(index, physical, flags);
    }

    bool kernel_mapping::map(paddr_t physical, usz bytes, mapping_flags) {
        if (bytes == 0)
            return false;

        const u64 offset     = physical & page_mask;
        const u64 page       = physical - offset;
        const u64 span       = offset + bytes;
        const u64 page_count = span / page_size + (span % page_size != 0);

        if (span < offset || page_count == 0 || page_count > ~usz{0})
            return false;

        if (!reserve(static_cast<usz>(page_count)))
            return false;

        for (usz index = 0; index < _pages; ++index) {
            if (!install(index, page + static_cast<u64>(index) * page_size)) {
                release();

                return false;
            }
        }

        _offset = offset;

        return true;
    }

    bool kernel_mapping::map_exclusive(paddr_t physical, usz bytes, mapping_flags flags) {
        return map(physical, bytes, flags);
    }

    void kernel_mapping::release() {
        _base   = 0;
        _pages  = 0;
        _mapped = 0;
        _offset = 0;
    }

    void* kernel_mapping::address(usz index) const {
        if (_base <= 1 || index >= _mapped)
            return nullptr;

        return reinterpret_cast<void*>(static_cast<usz>(_base + index * page_size));
    }

    void* kernel_mapping::mapped_address() const {
        auto* base = address();

        return base == nullptr ? nullptr : static_cast<u8*>(base) + _offset;
    }

    void kernel_mapping::swap(kernel_mapping& other) noexcept {
        kernel_mapping held(static_cast<kernel_mapping&&>(other));

        other = static_cast<kernel_mapping&&>(*this);
        *this = static_cast<kernel_mapping&&>(held);
    }
} // namespace astia::mm

#elif !defined(ASTIA_HOST_TEST)
#include <astia/arch/mmio.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/mm/heap.hpp>

namespace astia::mm {
    namespace {
        struct extent {
            u64 base  = 0;
            u64 bytes = 0;
        };

        constexpr usz extent_capacity = 512;

        core::spinlock window_lock;
        extent         extents[extent_capacity]{};
        usz            extent_count = 0;
        u64            window_base  = 0;
        u64            window_limit = 0;

        usz lower_bound(u64 base) {
            usz index = 0;

            while (index < extent_count && extents[index].base < base) {
                ++index;
            }

            return index;
        }

        bool configure_window() {
            if (window_limit != 0)
                return true;

            const arch::mmio_window_bounds bounds = arch::mmio_window();

            const u64 span = bounds.limit > bounds.base ? bounds.limit - bounds.base : 0;

            if (span < 2 * page_size)
                return false;

            // Generic MMIO owns the lower half. The RAM window uses the upper
            // half so the two allocators never hand out the same VA.
            window_base  = bounds.base + span / 2;
            window_limit = bounds.limit;

            return window_base < window_limit;
        }

        bool allocate_extent(u64 bytes, u64& base) {
            if (bytes == 0 || !configure_window() || extent_count == extent_capacity)
                return false;

            usz index  = 0;
            u64 cursor = window_base;

            while (index < extent_count) {
                const extent& item = extents[index];

                if (item.base > cursor && item.base - cursor >= bytes)
                    break;

                if (item.base + item.bytes > cursor)
                    cursor = item.base + item.bytes;

                ++index;
            }

            if (cursor > window_limit || bytes > window_limit - cursor)
                return false;

            for (usz i = extent_count; i > index; --i) {
                extents[i] = extents[i - 1];
            }

            extents[index] = {cursor, bytes};

            ++extent_count;

            base = cursor;

            return true;
        }

        bool release_extent(u64 base, u64 bytes) {
            const usz index = lower_bound(base);

            if (index == extent_count || extents[index].base != base ||
                extents[index].bytes != bytes)
                return false;

            for (usz i = index; i + 1 < extent_count; ++i) {
                extents[i] = extents[i + 1];
            }

            --extent_count;

            return true;
        }
    } // namespace

    kernel_mapping::~kernel_mapping() {
        release();
    }

    kernel_mapping::kernel_mapping(kernel_mapping&& other) noexcept
        : _base(other._base), _pages(other._pages), _mapped(other._mapped),
          _offset(other._offset), _installed(other._installed) {
        other._base      = 0;
        other._pages     = 0;
        other._mapped    = 0;
        other._offset    = 0;
        other._installed = nullptr;
    }

    kernel_mapping& kernel_mapping::operator=(kernel_mapping&& other) noexcept {
        if (this != &other) {
            release();

            _base            = other._base;
            _pages           = other._pages;
            _mapped          = other._mapped;
            _offset          = other._offset;
            _installed       = other._installed;
            other._base      = 0;
            other._pages     = 0;
            other._mapped    = 0;
            other._offset    = 0;
            other._installed = nullptr;
        }

        return *this;
    }

    bool kernel_mapping::reserve(usz pages) {
        release();

        if (pages == 0 || static_cast<u64>(pages) > (~u64{0} / page_size))
            return false;

        const u64 bytes = static_cast<u64>(pages) * page_size;

        arch::interrupt_spinlock_guard guard(window_lock);

        if (!allocate_extent(bytes, _base))
            return false;

        auto installed = heap::alloc_zeroed(pages);
        if (!installed) {
            (void) release_extent(_base, bytes);

            _base = 0;

            return false;
        }

        _installed = installed.value;
        _pages     = pages;
        _mapped    = 0;
        _offset    = 0;

        return true;
    }

    bool kernel_mapping::install(usz index, paddr_t physical, mapping_flags flags) {
        if (_base == 0 || index >= _pages || (physical & page_mask) != 0)
            return false;

        if (_installed[index] != 0)
            return true;

        auto space = address_space::kernel();

        if (!space.valid())
            return false;

        if (!space.map(_base + static_cast<u64>(index) * page_size, physical, 1, flags))
            return false;

        _installed[index] = 1;

        ++_mapped;

        return true;
    }

    bool kernel_mapping::remap(usz index, paddr_t physical, mapping_flags flags) {
        if (_base == 0 || index >= _pages || (physical & page_mask) != 0)
            return false;

        auto space = address_space::kernel();

        if (!space.valid())
            return false;

        if (!space.map(_base + static_cast<u64>(index) * page_size, physical, 1, flags))
            return false;

        if (_installed[index] == 0) {
            _installed[index] = 1;

            ++_mapped;
        }

        return true;
    }

    bool kernel_mapping::remap_exclusive(usz index, paddr_t physical,
                                         mapping_flags flags) {
        if (_base == 0 || index >= _pages || (physical & page_mask) != 0)
            return false;

        auto space = address_space::kernel();

        if (!space.valid() ||
            !space.map_exclusive(_base + static_cast<u64>(index) * page_size, physical, 1,
                                 flags))
            return false;

        if (_installed[index] == 0) {
            _installed[index] = 1;

            ++_mapped;
        }

        return true;
    }

    bool kernel_mapping::map(paddr_t physical, usz bytes, mapping_flags flags) {
        return map_impl(physical, bytes, flags, false);
    }

    bool kernel_mapping::map_exclusive(paddr_t physical, usz bytes, mapping_flags flags) {
        return map_impl(physical, bytes, flags, true);
    }

    bool kernel_mapping::map_impl(paddr_t physical, usz bytes, mapping_flags flags,
                                  bool exclusive) {
        if (bytes == 0)
            return false;

        const u64 offset = physical & page_mask;
        const u64 page   = physical - offset;

        if (bytes > ~u64{0} - offset)
            return false;

        const u64 span       = offset + bytes;
        const u64 page_count = span / page_size + (span % page_size != 0);

        if (page_count == 0 || page_count > ~usz{0} || page_count > (~u64{0} / page_size))
            return false;

        const usz pages = static_cast<usz>(page_count);

        if (!reserve(pages))
            return false;

        auto space = address_space::kernel();

        if (!space.valid()) {
            release();

            return false;
        }

        const bool mapped = exclusive ? space.map_exclusive(_base, page, pages, flags)
                                      : space.map(_base, page, pages, flags);
        if (!mapped) {
            // page_map::map may have installed a prefix before reporting an
            // allocation failure. Mark every slot so release() tears down any
            // partial mapping; unmapping an absent slot is harmless.
            for (usz index = 0; index < pages; ++index) {
                _installed[index] = 1;
            }

            _mapped = pages;

            release();

            return false;
        }

        for (usz index = 0; index < pages; ++index) {
            _installed[index] = 1;
        }

        _mapped = pages;
        _offset = offset;

        return true;
    }

    void kernel_mapping::release() {
        if (_base == 0)
            return;

        auto                           space = address_space::kernel();
        arch::interrupt_spinlock_guard guard(window_lock);

        if (space.valid()) {
            for (usz i = 0; i < _pages; ++i) {
                if (_installed[i] != 0)
                    (void) space.unmap(_base + static_cast<u64>(i) * page_size);
            }
        }

        (void) release_extent(_base, static_cast<u64>(_pages) * page_size);
        heap::free(_installed);

        _base      = 0;
        _pages     = 0;
        _mapped    = 0;
        _offset    = 0;
        _installed = nullptr;
    }

    void* kernel_mapping::address(usz index) const {
        if (_base == 0 || index >= _pages || _installed[index] == 0)
            return nullptr;

        return reinterpret_cast<void*>(_base + static_cast<u64>(index) * page_size);
    }

    void* kernel_mapping::mapped_address() const {
        auto* base = address();

        return base == nullptr ? nullptr : static_cast<u8*>(base) + _offset;
    }

    void kernel_mapping::swap(kernel_mapping& other) noexcept {
        const u64 base   = _base;
        const usz pages  = _pages;
        const usz mapped = _mapped;
        const u64 offset = _offset;

        u8* installed = _installed;

        _base            = other._base;
        _pages           = other._pages;
        _mapped          = other._mapped;
        _offset          = other._offset;
        _installed       = other._installed;
        other._base      = base;
        other._pages     = pages;
        other._mapped    = mapped;
        other._offset    = offset;
        other._installed = installed;
    }
} // namespace astia::mm

#else

namespace astia::mm {
    kernel_mapping::~kernel_mapping() = default;

    kernel_mapping::kernel_mapping(kernel_mapping&& other) noexcept
        : _base(other._base), _pages(other._pages), _mapped(other._mapped),
          _offset(other._offset), _installed(other._installed) {
        other._base      = 0;
        other._pages     = 0;
        other._mapped    = 0;
        other._offset    = 0;
        other._installed = nullptr;
    }

    kernel_mapping& kernel_mapping::operator=(kernel_mapping&& other) noexcept {
        if (this != &other) {
            _base            = other._base;
            _pages           = other._pages;
            _mapped          = other._mapped;
            _offset          = other._offset;
            _installed       = other._installed;
            other._base      = 0;
            other._pages     = 0;
            other._mapped    = 0;
            other._offset    = 0;
            other._installed = nullptr;
        }

        return *this;
    }

    bool kernel_mapping::reserve(usz pages) {
        _pages     = pages;
        _mapped    = 0;
        _base      = pages == 0 ? 0 : 1;
        _offset    = 0;
        _installed = nullptr;

        return pages != 0;
    }

    bool kernel_mapping::install(usz index, paddr_t, mapping_flags) {
        if (_base == 0 || index != _mapped || index >= _pages)
            return false;

        ++_mapped;

        return true;
    }

    bool kernel_mapping::remap(usz index, paddr_t, mapping_flags) {
        return _base != 0 && index < _pages;
    }

    bool kernel_mapping::remap_exclusive(usz index, paddr_t physical,
                                         mapping_flags flags) {
        return remap(index, physical, flags);
    }

    bool kernel_mapping::map(paddr_t physical, usz bytes, mapping_flags) {
        if (bytes == 0)
            return false;

        const u64 offset     = physical & page_mask;
        const u64 span       = offset + bytes;
        const u64 page_count = span / page_size + (span % page_size != 0);

        if (span < offset || page_count == 0 || page_count > ~usz{0})
            return false;

        const usz pages = static_cast<usz>(page_count);

        if (!reserve(pages))
            return false;

        for (usz index = 0; index < pages; ++index) {
            if (!install(index, 0)) {
                release();

                return false;
            }
        }

        _offset = offset;

        return true;
    }

    bool kernel_mapping::map_exclusive(paddr_t physical, usz bytes, mapping_flags flags) {
        return map(physical, bytes, flags);
    }

    void kernel_mapping::release() {
        _base      = 0;
        _pages     = 0;
        _mapped    = 0;
        _offset    = 0;
        _installed = nullptr;
    }

    void* kernel_mapping::address(usz) const {
        return nullptr;
    }

    void* kernel_mapping::mapped_address() const {
        return nullptr;
    }

    void kernel_mapping::swap(kernel_mapping& other) noexcept {
        const u64 base   = _base;
        const usz pages  = _pages;
        const usz mapped = _mapped;
        const u64 offset = _offset;

        u8* installed = _installed;

        _base            = other._base;
        _pages           = other._pages;
        _mapped          = other._mapped;
        _offset          = other._offset;
        _installed       = other._installed;
        other._base      = base;
        other._pages     = pages;
        other._mapped    = mapped;
        other._offset    = offset;
        other._installed = installed;
    }
} // namespace astia::mm

#endif
