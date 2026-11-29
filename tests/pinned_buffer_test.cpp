#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/pinned_buffer.hpp>

#include "mm_arena.hpp"
#include "test.hpp"

// What the pin contract says, encoded here so a change to any of it fails a
// test rather than a device:
//
//  * acquire() refuses a null region, an empty range and any page of the range
//    outside the region; a refusal takes no reference and leaves no partial
//    pin behind.
//  * acquire() on a buffer that already holds a pin is refused, not
//    refcounted: the first pin stays valid and unchanged, and the caller must
//    release() or move-assign to replace it (pinned_buffer.hpp).
//  * release() is idempotent and safe on an empty buffer, and drops exactly
//    the references acquire() took.
//  * direct()/phys() name only pages in [0, pages()); everything else is
//    nullptr/invalid_frame, including an index that would wrap.
//  * the pin is a snapshot: it keeps the frames and the region object alive
//    while the mapping that created it is unmapped or re-mapped.
//  * moving transfers ownership rather than duplicating it, and move-assign
//    releases the target's previous pin.
//
// Every test checks the post-condition — per-page coverage, the allocation
// reference, destination marks, and the frame/heap baselines — not just the
// return code.

namespace {
    using astia::mm::frame_allocator;
    using astia::mm::phys_region;
    using astia::mm::pinned_buffer;
    using astia_test::init_mm_world;

    struct baseline {
        astia::usz frames;
        astia::usz heap_bytes;
    };

    baseline take_baseline() {
        init_mm_world();

        return {astia::mm::kernel_frames().available_frames(), astia::mm::heap::used()};
    }

    // Nothing leaked: the frames are back in the allocator and the region
    // object, its identity and its counter arrays are back in the heap.
    bool reclaimed(const baseline& before) {
        return astia::mm::kernel_frames().available_frames() == before.frames &&
               astia::mm::heap::used() == before.heap_bytes;
    }

    // The region's pages are back to the single mapping reference a freshly
    // created region carries, so a pin left no coverage behind.
    bool coverage_is_exclusive(phys_region* region) {
        for (astia::usz page = 0; page < region->pages(); ++page) {
            if (!region->uniquely_held(page))
                return false;
        }

        return true;
    }

    bool no_destination_marks(phys_region* region) {
        for (astia::usz page = 0; page < region->pages(); ++page) {
            if (region->destination_pinned(page))
                return false;
        }

        return true;
    }

    // Exhaust one page's destination counter so the next mark on it fails.
    astia::usz fill_destination_marks(phys_region* region, astia::usz page) {
        astia::usz marks = 0;

        while (region->retain_destination(page, 1)) {
            ++marks;
        }

        return marks;
    }

    void drain_destination_marks(phys_region* region, astia::usz page) {
        while (region->destination_pinned(page)) {
            region->release_destination(page, 1);
        }
    }
} // namespace

ASTIA_TEST(pinned_buffer_refuses_a_zero_length_pin) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(2, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    // An empty range is not a pin: at the start, inside the region, and at
    // the first page past it, with and without the destination mark.
    ASTIA_CHECK(!pin.acquire(region, 0, 0, false));
    ASTIA_CHECK(!pin.acquire(region, 1, 0, true));
    ASTIA_CHECK(!pin.acquire(region, region->pages(), 0, false));

    ASTIA_CHECK(!pin.valid());
    ASTIA_CHECK(pin.pages() == 0);
    ASTIA_CHECK(pin.direct(0) == nullptr);
    ASTIA_CHECK(pin.phys(0) == frame_allocator::invalid_frame);

    // The refused pins took nothing, in the region or in the allocator.
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));
    ASTIA_CHECK(no_destination_marks(region));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 2);

    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_refuses_a_range_beyond_the_region) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(3, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    ASTIA_CHECK(!pin.acquire(region, 0, 4, false)); // one page too many
    ASTIA_CHECK(!pin.acquire(region, 1, 3, false)); // starts inside, ends past
    ASTIA_CHECK(!pin.acquire(region, 2, 2, true));  // off the end and a destination
    ASTIA_CHECK(!pin.acquire(region, 3, 1, false)); // first page past the end
    // Neither a wrapping first page nor a wrapping count may reach a page.
    ASTIA_CHECK(!pin.acquire(region, ~astia::usz{0}, 1, false));
    ASTIA_CHECK(!pin.acquire(region, 0, ~astia::usz{0}, false));

    ASTIA_CHECK(!pin.valid());
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));
    ASTIA_CHECK(no_destination_marks(region));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 3);

    // The refusals left the buffer able to take a legal pin, which is the
    // proof that none of them recorded a partial range.
    ASTIA_CHECK(pin.acquire(region, 1, 2, true));
    ASTIA_CHECK(pin.direct(0) == region->page_direct(1));
    ASTIA_CHECK(region->references() == 2);
    ASTIA_CHECK(region->destination_pinned(1));
    ASTIA_CHECK(region->destination_pinned(2));
    ASTIA_CHECK(region->uniquely_held(0));

    pin.release();
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));
    ASTIA_CHECK(no_destination_marks(region));
    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_rolls_back_share_when_the_destination_pin_fails) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(2, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    for (astia::usz page = 0; page < region->pages(); ++page) {
        fill_destination_marks(region, page);
    }

    ASTIA_CHECK(region->destination_pinned(0));
    ASTIA_CHECK(region->destination_pinned(1));

    pinned_buffer pin;

    // share_range() succeeded and the destination mark then failed.  The
    // coverage it took must be dropped again: the buffer reports no pin and
    // the region is exactly as it was before the call.
    ASTIA_CHECK(!pin.acquire(region, 0, 2, true));
    ASTIA_CHECK(!pin.valid());
    ASTIA_CHECK(pin.pages() == 0);
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));

    // The overflowed marks belong to the pins that took them, not to this
    // failed acquire, so clearing them is the caller's job.
    for (astia::usz page = 0; page < region->pages(); ++page) {
        drain_destination_marks(region, page);
    }

    ASTIA_CHECK(no_destination_marks(region));
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 2);

    // And a destination pin works again once the counter has room.
    ASTIA_CHECK(pin.acquire(region, 0, 2, true));
    ASTIA_CHECK(region->destination_pinned(0));
    pin.release();
    ASTIA_CHECK(no_destination_marks(region));
    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_refuses_a_second_acquire_of_the_same_range) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(4, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    ASTIA_CHECK(pin.acquire(region, 1, 2, true));
    ASTIA_CHECK(region->references() == 2); // coverage + allocation reference
    ASTIA_CHECK(!region->uniquely_held(1));
    ASTIA_CHECK(!region->uniquely_held(2));

    // Rejected, not refcounted.  The identical range and a different one are
    // both refused, and neither adds a reference or a mark to any page.
    ASTIA_CHECK(!pin.acquire(region, 1, 2, true));
    ASTIA_CHECK(!pin.acquire(region, 1, 2, false));
    ASTIA_CHECK(!pin.acquire(region, 0, 1, false));
    ASTIA_CHECK(!pin.acquire(region, 2, 2, true));

    ASTIA_CHECK(region->references() == 2);
    ASTIA_CHECK(pin.valid());
    ASTIA_CHECK(pin.pages() == 2);
    ASTIA_CHECK(pin.direct(0) == region->page_direct(1));
    ASTIA_CHECK(pin.direct(1) == region->page_direct(2));
    ASTIA_CHECK(pin.phys(0) == region->page_base(1));
    ASTIA_CHECK(pin.phys(1) == region->page_base(2));
    ASTIA_CHECK(region->destination_pinned(1));
    ASTIA_CHECK(region->destination_pinned(2));
    ASTIA_CHECK(region->uniquely_held(0));
    ASTIA_CHECK(region->uniquely_held(3));

    // One release drops exactly the pair the first acquire took.
    pin.release();
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));
    ASTIA_CHECK(no_destination_marks(region));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 4);

    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_release_without_acquire_is_a_noop) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(2, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    for (int call = 0; call < 3; ++call) {
        pin.release();
        ASTIA_CHECK(!pin.valid());
        ASTIA_CHECK(pin.pages() == 0);
        ASTIA_CHECK(pin.direct(0) == nullptr);
        ASTIA_CHECK(pin.phys(0) == frame_allocator::invalid_frame);
    }

    // A release on an empty buffer must not touch a region it never pinned.
    ASTIA_CHECK(region->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(region));
    ASTIA_CHECK(no_destination_marks(region));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 2);

    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_acquire_release_balances_every_cycle) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(3, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    for (astia::usz cycle = 0; cycle < 9; ++cycle) {
        const astia::usz first = cycle % region->pages();

        const bool destination = (cycle % 2) == 0;

        ASTIA_CHECK(pin.acquire(region, first, 1, destination));
        ASTIA_CHECK(pin.pages() == 1);
        ASTIA_CHECK(region->references() == 2);
        ASTIA_CHECK(!region->uniquely_held(first));
        ASTIA_CHECK(region->destination_pinned(first) == destination);

        pin.release();
        ASTIA_CHECK(!pin.valid());
        ASTIA_CHECK(region->references() == 1);
        ASTIA_CHECK(coverage_is_exclusive(region));
        ASTIA_CHECK(no_destination_marks(region));
        ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 3);
    }

    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_survives_a_page_table_change) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(4, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    ASTIA_CHECK(pin.acquire(region, 1, 2, true));

    void* const      window = pin.direct(0);
    const astia::u64 first  = pin.phys(0);
    const astia::u64 second = pin.phys(1);

    // The mapping changes under the pin: a truncation drops page 3, then the
    // whole VMA goes away and its last ordinary reference goes with it.  The
    // neighbouring frame is reclaimed; the pinned window is a snapshot of the
    // frames, not of the mapping, so it stays.
    ASTIA_CHECK(region->unmap_range(3, 1));
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 3);
    region->release();
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 2);

    ASTIA_CHECK(pin.valid());
    ASTIA_CHECK(pin.pages() == 2);
    ASTIA_CHECK(pin.contiguous());
    ASTIA_CHECK(pin.direct(0) == window);
    ASTIA_CHECK(pin.direct(1) ==
                static_cast<astia::u8*>(window) + phys_region::frame_size);
    ASTIA_CHECK(pin.phys(0) == first);
    ASTIA_CHECK(pin.phys(1) == second);

    // The bytes are the same bytes the operation was handed — the frames were
    // never freed, and the destination mark keeps a CoW split off them.
    auto* bytes = static_cast<astia::u8*>(window);

    bytes[0]                           = 0x5a;
    bytes[phys_region::frame_size - 1] = 0xa5;

    ASTIA_CHECK(static_cast<astia::u8*>(pin.direct(0))[0] == 0x5a);
    ASTIA_CHECK(static_cast<astia::u8*>(pin.direct(0))[phys_region::frame_size - 1] ==
                0xa5);
    ASTIA_CHECK(pin.direct(1) != pin.direct(0));
    ASTIA_CHECK(static_cast<astia::u8*>(pin.direct(1))[0] == 0);

    pin.release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_names_exactly_its_pages) {
    const auto before = take_baseline();
    auto*      region = phys_region::create(4, true);

    ASTIA_CHECK(region != nullptr);

    if (region == nullptr)
        return;

    pinned_buffer pin;

    ASTIA_CHECK(pin.acquire(region, 1, 2, false));

    // The first and last pinned pages name the region's frames, not the
    // region's first or the pin's own first page.
    ASTIA_CHECK(pin.direct(0) == region->page_direct(1));
    ASTIA_CHECK(pin.direct(1) == region->page_direct(2));
    ASTIA_CHECK(pin.phys(0) == region->page_base(1));
    ASTIA_CHECK(pin.phys(1) == region->page_base(2));

    // One past the pin is rejected, not resolved to the region's next frame;
    // invalid_frame is all bits set, which no page-aligned frame can be.
    ASTIA_CHECK(pin.phys(2) == frame_allocator::invalid_frame);
    ASTIA_CHECK(pin.phys(2) != region->page_base(3));
    ASTIA_CHECK(pin.direct(2) == nullptr);

    // A huge index is rejected before _first + index can wrap back into the
    // pin.
    ASTIA_CHECK(pin.phys(~astia::usz{0}) == frame_allocator::invalid_frame);
    ASTIA_CHECK(pin.direct(~astia::usz{0}) == nullptr);

    // Bounds checks allocate nothing and take nothing.
    ASTIA_CHECK(region->references() == 2);
    ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == before.frames - 4);

    pin.release();
    region->release();
    ASTIA_CHECK(reclaimed(before));
}

ASTIA_TEST(pinned_buffer_move_transfers_the_pin) {
    const auto before = take_baseline();
    auto*      first  = phys_region::create(2, true);
    auto*      second = phys_region::create(2, true);

    ASTIA_CHECK(first != nullptr);
    ASTIA_CHECK(second != nullptr);

    if (first == nullptr || second == nullptr)
        return;

    pinned_buffer target;

    ASTIA_CHECK(target.acquire(second, 1, 1, true));
    ASTIA_CHECK(second->references() == 2);

    {
        pinned_buffer source;

        ASTIA_CHECK(source.acquire(first, 0, 2, true));

        // Move-construction transfers the single ownership.  The source is
        // not touched again: the header promises that a pin changes owner
        // rather than being duplicated, so the only thing asked of the
        // moved-from buffer is that it can end its scope without releasing
        // what it gave away.
        pinned_buffer moved{static_cast<pinned_buffer&&>(source)};

        ASTIA_CHECK(moved.valid());
        ASTIA_CHECK(moved.pages() == 2);
        ASTIA_CHECK(moved.direct(0) == first->page_direct(0));
        ASTIA_CHECK(moved.phys(1) == first->page_base(1));
        ASTIA_CHECK(first->references() == 2);

        // Move-assignment is the "drop any stale pin" step of slot
        // recycling: the target's existing pin goes first, then it takes the
        // source's.  `moved` is not touched afterwards either.
        target = static_cast<pinned_buffer&&>(moved);

        ASTIA_CHECK(second->references() == 1);
        ASTIA_CHECK(!second->destination_pinned(1));
        ASTIA_CHECK(first->references() == 2);
    }

    // Both moved-from buffers are gone.  Neither released the pin it handed
    // away, so the destination still owns the only pair of references — which
    // is what makes the transfer, rather than a second owner, observable.
    ASTIA_CHECK(target.valid());
    ASTIA_CHECK(target.pages() == 2);
    ASTIA_CHECK(target.direct(0) == first->page_direct(0));
    ASTIA_CHECK(target.phys(1) == first->page_base(1));
    ASTIA_CHECK(first->references() == 2);
    ASTIA_CHECK(first->destination_pinned(0));
    ASTIA_CHECK(first->destination_pinned(1));

    // Self-move must leave the pin alone instead of releasing it twice.
    auto& alias = target;

    target = static_cast<pinned_buffer&&>(alias);

    ASTIA_CHECK(target.valid());
    ASTIA_CHECK(first->references() == 2);
    ASTIA_CHECK(first->destination_pinned(0));

    target.release();
    ASTIA_CHECK(first->references() == 1);
    ASTIA_CHECK(coverage_is_exclusive(first));
    ASTIA_CHECK(no_destination_marks(first));
    ASTIA_CHECK(second->references() == 1);
    ASTIA_CHECK(no_destination_marks(second));

    first->release();
    second->release();
    ASTIA_CHECK(reclaimed(before));
}
