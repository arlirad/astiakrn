#include <astia/arch/spinlock_guard.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame_allocator.hpp>

// Provided by the linker script (cmake/linker/virt-x86_64.ld).
extern "C" char __kernel_start[];
extern "C" char __kernel_end[];

namespace astia::mm {
    namespace {
        void* identity_access(u64 physical) {
            return reinterpret_cast<void*>(static_cast<usz>(physical));
        }

        u64 identity_physical(const void* address) {
            return reinterpret_cast<u64>(address);
        }

        constexpr u64 frame_floor(u64 address) {
            return address / frame_allocator::frame_size;
        }

        constexpr u64 frame_ceil(u64 address) {
            return frame_floor(address) + (address % frame_allocator::frame_size != 0);
        }

        /// A half-open physical span that the bitmap must not touch.
        struct occupied_range {
            u64 base = 0;
            u64 end  = 0;
        };

        /// The kernel image, the first MiB and the loader's boot data. Sized
        /// for the worst case: memory_map's fixed capacity plus those two.
        class occupied_ranges {
            public:
            void add(u64 base, u64 size) {
                u64 end = 0;

                if (size == 0 || _count == max_ranges || !range_end(base, size, end))
                    return;

                _ranges[_count++] = {base, end};
            }

            const occupied_range* begin() const {
                return _ranges;
            }

            const occupied_range* end() const {
                return _ranges + _count;
            }

            private:
            static constexpr usz max_ranges = memory_map::max_regions + 2;

            occupied_range _ranges[max_ranges]{};
            usz            _count = 0;
        };

        /// Lowest usable span at or above `from`, frame-aligned and inside one
        /// region. False when no usable region extends past `from`.
        bool next_usable_span(const memory_map& map, u64 from, u64& base, u64& end) {
            bool found = false;

            for (const auto& region : map) {
                if (region.type != memory_type::usable)
                    continue;

                u64 stop = 0;

                if (!region_end(region, stop))
                    continue;

                const u64 start = align_up(region.base < from ? from : region.base,
                                           frame_allocator::frame_size);
                if (start >= stop)
                    continue;

                if (!found || start < base) {
                    base  = start;
                    end   = stop;
                    found = true;
                }
            }

            return found;
        }

        u64 locate_free_span(const memory_map& map, const occupied_ranges& occupied,
                             u64 size, u64 from) {
            constexpr u64 frame = frame_allocator::frame_size;

            u64 cursor = align_up(from, frame);

            while (true) {
                u64 base = 0;
                u64 end  = 0;

                if (!next_usable_span(map, cursor, base, end))
                    return frame_allocator::invalid_frame;

                cursor = base;

                u64 request_end = 0;

                if (!range_end(cursor, size, request_end)) {
                    cursor = end;

                    continue;
                }

                if (end < request_end) {
                    cursor = end;

                    continue;
                }

                bool blocked = false;

                for (const auto& range : occupied) {
                    if (range.end <= cursor || range.base >= request_end)
                        continue;

                    cursor  = align_up(range.end, frame);
                    blocked = true;

                    break;
                }

                if (!blocked)
                    return cursor;

                if (cursor < base)
                    return frame_allocator::invalid_frame;
            }
        }
    } // namespace

    const char* frame_allocator::init_error_text(init_error error) {
        switch (error) {
        case init_error::none:
            return "ok";
        case init_error::no_usable_memory:
            return "no usable memory";
        case init_error::no_bitmap_span:
            return "no span can hold the bitmap";
        }

        return "unknown";
    }

    frame_allocator::init_result frame_allocator::init(const memory_map& map) {
        memory_map none;

        return init(map, none);
    }

    frame_allocator::init_result frame_allocator::init(const memory_map& map,
                                                       const memory_map& reserved) {
        arch::interrupt_spinlock_guard guard(_lock);

        init_result result;

        // Track everything up to the highest usable byte.
        u64 limit = 0;

        for (const auto& region : map) {
            if (region.type != memory_type::usable)
                continue;

            u64 top = 0;

            if (!region_end(region, top)) {
                ++result.dropped_regions;

                continue;
            }

            if (frame_ceil(region.base) >= frame_floor(top))
                ++result.dropped_regions;

            if (top > limit)
                limit = top;
        }

        const usz frame_count = limit / frame_size;
        const usz words       = (frame_count + 63) / 64;

        occupied_ranges occupied;

        occupied.add(0x0, 0x100000);
        occupied.add(reinterpret_cast<u64>(__kernel_start),
                     reinterpret_cast<u64>(__kernel_end) -
                         reinterpret_cast<u64>(__kernel_start));

        for (const auto& region : reserved) {
            occupied.add(region.base, region.size);
        }

        // Place the bitmap in memory the map says is usable and that no boot
        // range claims: writing it must never destroy the initrd or a module.
        // Prefer right past the kernel image, then fall back to the lowest
        // span that fits.
        const u64 bitmap_bytes = words * sizeof(u64);

        result.usable_end   = limit;
        result.bitmap_bytes = bitmap_bytes;

        // A zero-frame map has no bitmap to place and cannot satisfy a single
        // allocation. Refuse it explicitly instead of publishing an allocator
        // whose every alloc() returns invalid_frame.
        if (frame_count == 0) {
            result.error = init_error::no_usable_memory;

            return result;
        }

        u64 bitmap_base = locate_free_span(map, occupied, bitmap_bytes,
                                           reinterpret_cast<u64>(__kernel_end));
        if (bitmap_base == invalid_frame)
            bitmap_base = locate_free_span(map, occupied, bitmap_bytes, 0);

        // Nowhere to put the bitmap means the allocator cannot be published:
        // callers see invalid_frame instead of boot data being overwritten.
        if (bitmap_base == invalid_frame) {
            result.error = init_error::no_bitmap_span;

            return result;
        }

        _frame_count     = frame_count;
        _words           = words;
        _bitmap_physical = bitmap_base;

        if (_access == nullptr)
            _access = identity_access;

        if (_physical == nullptr)
            _physical = identity_physical;

        // Access hooks can be arch callbacks (and may take paging locks), so
        // never invoke one while holding the allocator lock.  The allocator
        // is not published until the bitmap has been initialized below.
        const frame_access_fn access = _access;

        guard.unlock();

        u64* const bitmap = static_cast<u64*>(access(bitmap_base));

        arch::interrupt_spinlock_guard publish(_lock);

        _bitmap = bitmap;

        for (usz i = 0; i < _words; ++i) {
            _bitmap[i] = ~u64{0};
        }

        _free_count = 0;

        // Everything usable is initially free ...
        for (const auto& region : map) {
            if (region.type == memory_type::usable)
                mark_range(region.base, region.size, false);
        }

        // ... then we take back what the kernel owns: RAM below 1 MiB
        // (IVT/BDA/EBDA, ROM and the PVH option ROM holding start_info),
        // the kernel image itself, the loader's boot data and the bitmap.
        mark_range(0x0, 0x100000, true);
        mark_range(reinterpret_cast<u64>(__kernel_start),
                   reinterpret_cast<u64>(__kernel_end) -
                       reinterpret_cast<u64>(__kernel_start),
                   true);

        for (const auto& region : reserved) {
            mark_range(region.base, region.size, true);
        }

        mark_range(bitmap_base, _words * sizeof(u64), true);

        _ready = true;

        return result;
    }

    void frame_allocator::configure_access(frame_access_fn   access,
                                           frame_physical_fn physical) {
        arch::interrupt_spinlock_guard guard(_lock);
        const frame_access_fn   selected = access == nullptr ? identity_access : access;
        const frame_physical_fn inverse =
            physical == nullptr ? identity_physical : physical;

        const u64 physical_address = _bitmap_physical;

        guard.unlock();

        // As in init(), resolve the physical address without the allocator
        // lock: an arch access hook is external code and must not be called
        // in the allocator's critical section.
        u64* bitmap = physical_address == 0
                          ? nullptr
                          : static_cast<u64*>(selected(physical_address));

        arch::interrupt_spinlock_guard publish(_lock);

        _access   = selected;
        _physical = inverse;

        if (physical_address != 0)
            _bitmap = bitmap;
    }

    void frame_allocator::reserve(u64 physical, u64 size) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (_ready)
            mark_range(physical, size, true);
    }

    bool frame_allocator::is_used(usz index) const {
        return (_bitmap[index / 64] >> (index % 64)) & u64{1};
    }

    void frame_allocator::set_used(usz index, bool used) {
        u64& word = _bitmap[index / 64];

        const u64  mask     = u64{1} << (index % 64);
        const bool was_used = (word & mask) != 0;

        if (used == was_used)
            return;

        if (used) {
            word |= mask;

            --_free_count;
        }
        else {
            word &= ~mask;

            ++_free_count;
        }
    }

    void frame_allocator::mark_range(u64 base, u64 size, bool used) {
        u64 end = 0;

        if (size == 0 || !range_end(base, size, end))
            return;

        const u64 first = used ? frame_floor(base) : frame_ceil(base);
        const u64 last  = used ? frame_ceil(end) : frame_floor(end);
        const u64 stop  = last < _frame_count ? last : _frame_count;

        for (u64 index = first; index < stop; ++index) {
            set_used(static_cast<usz>(index), used);
        }
    }

    u64 frame_allocator::alloc(usz count, frame_flags flags, u64 physical_limit) {
        if (count == 0)
            return invalid_frame;

        arch::interrupt_spinlock_guard guard(_lock);

        if (!_ready || count > _free_count)
            return invalid_frame;

        // Find the first run of `count` free frames whose end stays within
        // the caller's physical address limit.
        usz  found = 0;
        usz  run   = 0;
        bool have  = false;

        // First-fit scan with a full-word skip: a bitmap word of all-used
        // frames costs one load instead of 64 bit tests.  The order is still
        // strictly first-fit, which the allocator contract and tests assert.
        for (usz index = 0; index < _frame_count;) {
            if ((index & 63u) == 0) {
                const u64 word = _bitmap[index >> 6];

                if (word == ~u64{0}) {
                    index += 64;
                    run = 0;

                    continue;
                }
            }

            if (is_used(index)) {
                run = 0;

                ++index;

                continue;
            }

            if (run == 0)
                found = index;

            if (++run == count) {
                const u64 end = (static_cast<u64>(found) + count) * frame_size;
                if (end <= physical_limit) {
                    have = true;

                    break;
                }

                run = 0;
            }

            ++index;
        }

        if (!have)
            return invalid_frame;

        for (usz index = found; index < found + count; ++index) {
            set_used(index, true);
        }

        const u64 frame = static_cast<u64>(found) * frame_size;

        if (has_flag(flags, frame_flags::zeroed)) {
            // The used bits reserve these frames until the caller receives
            // them. Copy the access hook under the bitmap lock, then keep the
            // potentially slow callback outside it.
            const frame_access_fn access = _access;

            guard.unlock();
            fill_zero(access(frame), static_cast<usz>(count) * frame_size);
        }

        return frame;
    }

    void frame_allocator::release(u64 frame, usz count) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (!_ready)
            return;

        const usz first = static_cast<usz>(frame / frame_size);

        for (usz index = first; index < first + count && index < _frame_count; ++index) {
            set_used(index, false);
        }
    }

    void frame_allocator::release_range(u64 base, u64 size) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (!_ready)
            return;

        // mark_range rounds the start up and the end down for the free
        // direction, so only frames fully covered by the span are released.
        mark_range(base, size, false);
    }

    frame_allocator& kernel_frames() {
        static frame_allocator instance;

        return instance;
    }
} // namespace astia::mm
