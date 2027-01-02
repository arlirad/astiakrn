#include <astia/bit.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>

// Provided by the linker script (cmake/linker/virt-x86_64.ld).
extern "C" char __kernel_start[];
extern "C" char __kernel_end[];

namespace astia::mm {
    namespace {
        using word_t = allocator::word_t;

        void* identity_access(u64 physical) {
            return reinterpret_cast<void*>(static_cast<usz>(physical));
        }

        u64 identity_physical(const void* address) {
            return reinterpret_cast<u64>(address);
        }

        constexpr u64 frame_floor(u64 address) {
            return address / allocator::frame_size;
        }

        constexpr u64 frame_ceil(u64 address) {
            return frame_floor(address) + (address % allocator::frame_size != 0);
        }

        /// A half-open physical span that the metadata must not touch.
        struct occupied_range {
            u64 base = 0;
            u64 end  = 0;
        };

        /// The kernel image, the first MiB and the loader's boot data.  Sized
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
            // A full reservation map plus the low 1 MiB, the kernel image
            // and the allocator's own metadata span.
            static constexpr usz max_ranges = memory_map::max_regions + 3;

            occupied_range _ranges[max_ranges]{};
            usz            _count = 0;
        };

        /// Lowest usable span at or above `from`, frame-aligned and inside one
        /// region.  False when no usable region extends past `from`.
        bool next_usable_span(const memory_map& map, u64 from, u64& base, u64& end) {
            bool found = false;

            for (const auto& region : map) {
                if (region.type != memory_type::usable)
                    continue;

                u64 stop = 0;

                if (!region_end(region, stop))
                    continue;

                const u64 start = align_up(region.base < from ? from : region.base,
                                           allocator::frame_size);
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
            constexpr u64 frame = allocator::frame_size;

            u64 cursor = align_up(from, frame);

            while (true) {
                u64 base = 0;
                u64 end  = 0;

                if (!next_usable_span(map, cursor, base, end))
                    return allocator::invalid_frame;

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
                    return allocator::invalid_frame;
            }
        }
    } // namespace

    const char* allocator::init_error_text(init_error error) {
        switch (error) {
        case init_error::none:
            return "ok";
        case init_error::no_usable_memory:
            return "no usable memory";
        case init_error::no_metadata_span:
            return "no span can hold the metadata";
        }

        return "unknown";
    }

    allocator::init_result allocator::init(const memory_map& map) {
        memory_map none;

        return init(map, none);
    }

    allocator::init_result allocator::init(const memory_map& map,
                                           const memory_map& reserved) {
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

        result.usable_end = limit;

        if (frame_count == 0) {
            result.error = init_error::no_usable_memory;

            return result;
        }

        constexpr usz zone_frames = usz{1} << zone_order;
        const usz     zone_count  = (frame_count + zone_frames - 1) / zone_frames;

        unsigned max_order = 0;

        while (max_order < zone_order && (usz{1} << max_order) < frame_count) {
            ++max_order;
        }

        usz words[max_orders]{};
        usz bitmap_bytes = 0;

        for (unsigned order = 0; order <= max_order; ++order) {
            const usz blocks = (frame_count + (usz{1} << order) - 1) >> order;

            words[order] = (blocks + word_bits - 1) / word_bits;
            bitmap_bytes += words[order] * sizeof(word_t);
        }

        const usz hints_bytes    = zone_count * (max_order + 1) * sizeof(word_t);
        const usz metadata_bytes = hints_bytes + bitmap_bytes;

        result.metadata_bytes = metadata_bytes;

        occupied_ranges occupied;

        occupied.add(0x0, 0x100000);
        occupied.add(reinterpret_cast<u64>(__kernel_start),
                     reinterpret_cast<u64>(__kernel_end) -
                         reinterpret_cast<u64>(__kernel_start));

        for (const auto& region : reserved) {
            occupied.add(region.base, region.size);
        }

        // Place the metadata in memory the map says is usable and that no boot
        // range claims, preferring right past the kernel image.
        u64 metadata_base = locate_free_span(map, occupied, metadata_bytes,
                                             reinterpret_cast<u64>(__kernel_end));
        if (metadata_base == invalid_frame)
            metadata_base = locate_free_span(map, occupied, metadata_bytes, 0);

        if (metadata_base == invalid_frame) {
            result.error = init_error::no_metadata_span;

            return result;
        }

        // The metadata is walked linearly (bitmaps, hints), so a per-access
        // mapping would fault on the second page.  Map the whole blob first.
        if (_mapper != nullptr) {
            const usz metadata_frames = (metadata_bytes + frame_size - 1) / frame_size;

            if (!_mapper(metadata_base, metadata_frames)) {
                result.error = init_error::no_metadata_span;

                return result;
            }
        }

        // Commit.  Nothing above touched the published state, so a failed
        // re-init leaves the previous allocator intact.
        _frame_count       = frame_count;
        _zone_count        = zone_count;
        _max_order         = max_order;
        _metadata_bytes    = metadata_bytes;
        _metadata_physical = metadata_base;

        if (_access == nullptr)
            _access = identity_access;

        if (_physical == nullptr)
            _physical = identity_physical;

        _metadata = static_cast<word_t*>(_access(metadata_base));
        _hints    = _metadata;

        usz offset = hints_bytes;

        for (unsigned order = 0; order <= max_order; ++order) {
            _words[order] = words[order];
            _bits[order] =
                reinterpret_cast<word_t*>(reinterpret_cast<u8*>(_metadata) + offset);
            offset += words[order] * sizeof(word_t);
        }

        for (usz i = 0; i < metadata_bytes / sizeof(word_t); ++i) {
            _metadata[i] = 0;
        }

        _free_count.store(0, memory_order::relaxed);

        for (unsigned order = 0; order < max_orders; ++order) {
            _order_free[order].store(0, memory_order::relaxed);
        }

        occupied.add(metadata_base, metadata_bytes);

        // Everything usable is initially free ...
        for (const auto& region : map) {
            if (region.type != memory_type::usable)
                continue;

            u64 end = 0;

            if (!region_end(region, end))
                continue;

            u64       cursor = align_up(region.base, frame_size);
            const u64 stop   = align_down(end, frame_size);

            while (cursor < stop) {
                const occupied_range* hit = nullptr;

                for (const auto& range : occupied) {
                    if (range.end <= cursor || range.base >= stop)
                        continue;

                    if (hit == nullptr || range.base < hit->base)
                        hit = &range;
                }

                if (hit == nullptr) {
                    free_frames(cursor / frame_size, (stop - cursor) / frame_size);

                    break;
                }

                const u64 gap_end = hit->base < stop ? hit->base : stop;
                if (gap_end > cursor)
                    free_frames(cursor / frame_size, (gap_end - cursor) / frame_size);

                const u64 next = align_up(hit->end, frame_size);

                cursor = next > cursor ? next : align_up(cursor + frame_size, frame_size);
            }
        }

        _ready = true;

        return result;
    }

    void allocator::configure_access(frame_access_fn access, frame_physical_fn physical) {
        _access   = access == nullptr ? identity_access : access;
        _physical = physical == nullptr ? identity_physical : physical;

        if (_metadata_physical == 0)
            return;

        _metadata = static_cast<word_t*>(_access(_metadata_physical));
        _hints    = _metadata;

        usz offset = _zone_count * (_max_order + 1) * sizeof(word_t);

        for (unsigned order = 0; order <= _max_order; ++order) {
            _bits[order] =
                reinterpret_cast<word_t*>(reinterpret_cast<u8*>(_metadata) + offset);
            offset += _words[order] * sizeof(word_t);
        }
    }

    usz allocator::available_frames() const {
        return static_cast<usz>(_free_count.load(memory_order::relaxed));
    }

    usz allocator::free_blocks(unsigned order) const {
        if (!_ready || order > _max_order)
            return 0;

        return static_cast<usz>(_order_free[order].load(memory_order::relaxed));
    }

    unsigned allocator::largest_free_order() const {
        if (!_ready)
            return 0;

        for (unsigned order = _max_order + 1; order-- > 0;) {
            if (_order_free[order].load(memory_order::relaxed) != 0)
                return order;
        }

        return 0;
    }

    usz allocator::block_count(unsigned order) const {
        return (_frame_count + (usz{1} << order) - 1) >> order;
    }

    word_t& allocator::hint_cell(usz zone, unsigned order) const {
        return _hints[zone * (_max_order + 1) + order];
    }

    word_t& allocator::bit_word(unsigned order, u64 block_index) const {
        return _bits[order][block_index / word_bits];
    }

    allocator::word_t allocator::bit_mask(u64 block_index) const {
        return word_t{1} << (block_index % word_bits);
    }

    bool allocator::claim_block(unsigned order, u64 block) {
        word_t& word = bit_word(order, block);

        const word_t mask = bit_mask(block);
        const word_t old  = atomic_ref<word_t>(word).fetch_and(static_cast<word_t>(~mask),
                                                               memory_order::acq_rel);

        if ((old & mask) == 0)
            return false;

        _free_count.fetch_sub(static_cast<word_t>(word_t{1} << order),
                              memory_order::relaxed);
        _order_free[order].fetch_sub(1, memory_order::relaxed);

        return true;
    }

    void allocator::publish_block(unsigned order, u64 block) {
        atomic_ref<word_t>(bit_word(order, block))
            .fetch_or(bit_mask(block), memory_order::release);
        _free_count.fetch_add(static_cast<word_t>(word_t{1} << order),
                              memory_order::relaxed);
        _order_free[order].fetch_add(1, memory_order::relaxed);
    }

    u64 allocator::scan_claim(unsigned order, usz zone, u64 frame_limit) {
        // Nothing free at this order: a scan would walk the whole bitmap
        // before alloc_order falls through to a split.
        if (_order_free[order].load(memory_order::relaxed) == 0)
            return invalid_frame;

        const u64 blocks = block_count(order);
        const u64 span   = u64{1} << (zone_order - order);
        const u64 first  = static_cast<u64>(zone) * span;

        if (first >= blocks)
            return invalid_frame;

        u64 last = first + span < blocks ? first + span : blocks;

        const u64 limit_blocks = frame_limit >> order;

        if (limit_blocks < last)
            last = limit_blocks;

        if (first >= last)
            return invalid_frame;

        word_t& hint = hint_cell(zone, order);

        const u64 hint_value = atomic_ref<word_t>(hint).load(memory_order::relaxed);
        const u64 start = hint_value >= first && hint_value < last ? hint_value : first;

        word_t* const words = _bits[order];

        for (unsigned pass = 0; pass < 2; ++pass) {
            const u64 begin = pass == 0 ? start : first;
            const u64 end   = pass == 0 ? last : start;

            for (u64 index = begin; index < end;) {
                const u64 word_index = index / word_bits;

                word_t word =
                    atomic_ref<word_t>(words[word_index]).load(memory_order::relaxed);

                word &= static_cast<word_t>(~word_t{0}) << (index % word_bits);

                if (word == 0) {
                    index = (word_index + 1) * word_bits;

                    continue;
                }

                const u64 candidate =
                    word_index * word_bits + astia::bit::countr_zero(word);
                if (candidate >= last)
                    break;

                if (claim_block(order, candidate)) {
                    // Leave the hint on the block just taken: after it is
                    // released the next scan starts on it instead of
                    // wrapping the whole bitmap.
                    atomic_ref<word_t>(hint).store(static_cast<word_t>(candidate),
                                                   memory_order::relaxed);

                    return candidate << order;
                }

                index = candidate + 1;
            }
        }

        return invalid_frame;
    }

    u64 allocator::alloc_order(unsigned order, usz zone, u64 frame_limit) {
        const u64 frame = scan_claim(order, zone, frame_limit);
        if (frame != invalid_frame)
            return frame;

        if (order == _max_order)
            return invalid_frame;

        const u64 big = alloc_order(order + 1, zone, frame_limit);
        if (big == invalid_frame)
            return invalid_frame;

        // The big block is ours at order + 1.  Hand the upper half to this
        // order and keep the lower half; both descend from a block whose
        // lower-order bits were clear.
        publish(order, big + (u64{1} << order));

        return big;
    }

    u64 allocator::trim_tail(u64 frame, unsigned order, usz count) {
        u64 tail      = frame + count;
        usz remaining = (usz{1} << order) - count;

        while (remaining != 0) {
            unsigned tail_order = 0;

            while (tail_order < order && (u64{1} << (tail_order + 1)) <= remaining &&
                   (tail & ((u64{1} << (tail_order + 1)) - 1)) == 0) {
                ++tail_order;
            }

            publish(tail_order, tail);

            tail += u64{1} << tail_order;
            remaining -= static_cast<usz>(u64{1} << tail_order);
        }

        return frame;
    }

    bool allocator::coalesce(unsigned order, usz zone, u64 frame_limit) {
        const u64 blocks = block_count(order);
        const u64 span   = u64{1} << (zone_order - order);
        const u64 first  = static_cast<u64>(zone) * span;

        if (first >= blocks)
            return false;

        u64 last = first + span < blocks ? first + span : blocks;

        const u64 limit_blocks = frame_limit >> order;

        if (limit_blocks < last)
            last = limit_blocks;

        if (first >= last)
            return false;

        word_t* const words = _bits[order];

        bool merged = false;

        for (u64 word_index = first / word_bits; word_index * word_bits < last;
             ++word_index) {
            word_t word =
                atomic_ref<word_t>(words[word_index]).load(memory_order::acquire);

            if (word_index * word_bits < first)
                word &= static_cast<word_t>(~word_t{0}) << (first % word_bits);

            // Even-positioned blocks whose odd buddy is also free.
            // 0x5555... for any word width: all-ones / 3.
            constexpr word_t even_bits = static_cast<word_t>(~word_t{0} / 3);
            word_t           pairs     = word & (word >> 1) & even_bits;

            while (pairs != 0) {
                const u64 block = word_index * word_bits + astia::bit::countr_zero(pairs);

                if (block + 1 >= last)
                    break;

                if (claim_block(order, block)) {
                    if (claim_block(order, block + 1)) {
                        publish_block(order + 1, block / 2);

                        merged = true;
                    }
                    else {
                        publish_block(order, block);
                    }
                }

                pairs &= pairs - 1;
            }
        }

        return merged;
    }

    bool allocator::compact(usz zone, u64 frame_limit) {
        bool merged = false;

        // Bottom-up: a parent created at `order` is seen when the pass
        // reaches `order + 1`.
        for (unsigned order = 0; order < _max_order; ++order) {
            merged = coalesce(order, zone, frame_limit) || merged;
        }

        return merged;
    }

    void allocator::free_frames(u64 frame, usz count) {
        // Frames outside the managed extent are not ours: the old allocator
        // ignored them (e.g. a region adopted at the top of the address
        // space), and callers rely on release being a no-op there.
        if (frame >= _frame_count)
            return;

        if (count > _frame_count - frame)
            count = _frame_count - frame;

        u64 cursor    = frame;
        usz remaining = count;

        while (remaining != 0) {
            unsigned order = 0;

            while (order < _max_order && (u64{1} << (order + 1)) <= remaining &&
                   (cursor & ((u64{1} << (order + 1)) - 1)) == 0) {
                ++order;
            }

            publish(order, cursor);

            cursor += u64{1} << order;
            remaining -= static_cast<usz>(u64{1} << order);
        }
    }

    u64 allocator::alloc(usz count, frame_flags flags, u64 physical_limit) {
        if (count == 0 || !_ready)
            return invalid_frame;

        unsigned order = 0;

        while ((usz{1} << order) < count) {
            ++order;

            if (order > _max_order)
                return invalid_frame;
        }

        const u64 frame_limit =
            physical_limit == no_physical_limit ? ~u64{0} : physical_limit / frame_size;

        u64 frame = invalid_frame;

        // Two rounds: the first tries the current free set, the second one
        // after a bottom-up compact has rebuilt bigger blocks from pairs.
        for (unsigned attempt = 0; attempt < 2 && frame == invalid_frame; ++attempt) {
            for (usz zone = 0; zone < _zone_count && frame == invalid_frame; ++zone) {
                frame = alloc_order(order, zone, frame_limit);
            }

            if (frame != invalid_frame)
                break;

            bool merged = false;

            for (usz zone = 0; zone < _zone_count; ++zone) {
                merged = compact(zone, frame_limit) || merged;
            }

            if (!merged)
                break;
        }

        if (frame == invalid_frame)
            return invalid_frame;

        if (count != (usz{1} << order))
            frame = trim_tail(frame, order, count);

        // Callers walk the returned run linearly, so every page has to be
        // reachable before it is handed out, not only the first one touched.
        if (_mapper != nullptr && !_mapper(frame * frame_size, count)) {
            free_frames(frame, count);

            return invalid_frame;
        }

        if (has_flag(flags, frame_flags::zeroed)) {
            // A frame accessor may be a one-page scratch mapping. Zero each
            // page through a fresh access instead of assuming the returned
            // pointer spans the whole physical run.
            for (usz index = 0; index < count; ++index) {
                fill_zero(to_virt((frame + index) * frame_size), frame_size);
            }
        }

        return frame * frame_size;
    }

    void allocator::release(u64 frame, usz count) {
        if (!_ready || count == 0)
            return;

        free_frames(frame / frame_size, count);
    }

    void allocator::release_range(u64 base, u64 size) {
        if (!_ready || size == 0)
            return;

        u64 end = 0;

        if (!range_end(base, size, end))
            return;

        const u64 first = align_up(base, frame_size) / frame_size;
        const u64 last  = align_down(end, frame_size) / frame_size;

        if (last > first)
            free_frames(first, static_cast<usz>(last - first));
    }

    void allocator::carve(u64 block, unsigned order, u64 first, u64 last) {
        const u64 span = u64{1} << order;
        const u64 end  = block + span;

        if (end <= first || block >= last) {
            publish(order, block);

            return;
        }

        if (block >= first && end <= last)
            return; // fully reserved

        if (order == 0)
            return; // partial edge frame stays reserved, like mark_range

        const u64 half = span / 2;

        carve(block, order - 1, first, last);
        carve(block + half, order - 1, first, last);
    }

    void allocator::reserve(u64 physical, u64 size) {
        // Boot-time only: this carves the range out of the free bitmaps but
        // does not participate in concurrent allocation protocols cleanly
        // (a thread may split a block while it is being carved).
        u64 end = 0;

        if (!_ready || !range_end(physical, size, end))
            return;

        const u64 first = frame_floor(physical);
        u64       last  = frame_ceil(end);

        if (first >= _frame_count)
            return;

        if (last > _frame_count)
            last = _frame_count;

        for (unsigned order = _max_order + 1; order-- > 0;) {
            const u64 span  = u64{1} << order;
            const u64 start = (first / span) * span;

            for (u64 block = start; block < last; block += span) {
                if (block + span <= first || block >= last)
                    continue;

                if (!claim(order, block))
                    continue;

                carve(block, order, first, last);
            }
        }
    }

    allocator& kernel_frames() {
        static allocator instance;

        return instance;
    }
} // namespace astia::mm
