#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/phys_window.hpp>

#include "../src/proc/tls_clone.hpp"
#include "arena.hpp"
#include "test.hpp"

namespace {
    using astia::operator""_kib;
    using astia::mm::phys_region;

    constexpr astia::usz page_bytes = phys_region::frame_size;

    bool fake_map(astia::u64, astia::u64) {
        return true;
    }

    astia::usz init_world() {
        astia_test::map_arena();

        static bool ready = false;
        if (!ready) {
            astia::mm::memory_map map;

            map.add(astia_test::arena_base, astia_test::arena_size,
                    astia::mm::memory_type::usable);
            astia::mm::kernel_frames().init(map);

            static astia::u8 region[64_kib];

            astia::mm::heap::configure(region, sizeof(region), fake_map);
            astia::mm::heap::init();

            ready = true;
        }

        return astia::mm::kernel_frames().available_frames();
    }

    void fill_page(phys_region& region, astia::usz index, astia::u8 value) {
        ASTIA_CHECK(region.ensure_page(index, true));

        astia::mm::phys_window window;
        auto*                  bytes = region.map_page(window, index)
                                           ? static_cast<astia::u8*>(window.address())
                                           : nullptr;

        ASTIA_CHECK(bytes != nullptr);

        if (bytes == nullptr)
            return;

        for (astia::usz i = 0; i < page_bytes; ++i) {
            bytes[i] = value;
        }
    }

    bool page_is(phys_region& region, astia::usz index, astia::u8 value,
                 astia::usz skip = page_bytes) {
        astia::mm::phys_window window;
        const auto*            bytes = region.map_page(window, index)
                                           ? static_cast<const astia::u8*>(window.address())
                                           : nullptr;
        if (bytes == nullptr)
            return false;

        for (astia::usz i = 0; i < page_bytes; ++i) {
            if (i >= skip && i < skip + sizeof(astia::u64))
                continue;

            if (bytes[i] != value)
                return false;
        }

        return true;
    }

    astia::u64 read_word(phys_region& region, astia::usz index, astia::usz offset) {
        astia::u64 value = 0;

        astia::mm::phys_window window;
        const auto*            bytes = region.map_page(window, index)
                                           ? static_cast<const astia::u8*>(window.address())
                                           : nullptr;

        if (bytes != nullptr)
            __builtin_memcpy(&value, bytes + offset, sizeof(value));

        return value;
    }

    astia::proc::mmap_region make_vma(phys_region& backing, astia::u64 base,
                                      astia::usz pages, astia::usz region_page) {
        astia::proc::mmap_region vma{};

        vma.base        = base;
        vma.pages       = pages;
        vma.backing     = &backing;
        vma.region_page = region_page;

        return vma;
    }
} // namespace

ASTIA_TEST(tls_clone_page_aligned_single_page_copies_image_and_self_pointer) {
    init_world();

    auto* backing = phys_region::create_lazy(1);

    ASTIA_CHECK(backing != nullptr);

    if (backing == nullptr)
        return;

    fill_page(*backing, 0, 0x41);

    auto source = make_vma(*backing, 0x200000, 1, 0);

    astia::proc::tls_thread_pointer tp{};

    ASTIA_CHECK(astia::proc::locate_tls_thread_pointer(source, 0x200010, tp));
    ASTIA_CHECK(tp.page.value == 0);
    ASTIA_CHECK(tp.byte_offset == 0x10);

    auto* copy = phys_region::create_lazy(source.pages);

    ASTIA_CHECK(copy != nullptr);

    if (copy != nullptr) {
        ASTIA_CHECK(astia::proc::clone_tls_image(source, *copy, tp, 0x300010));
        ASTIA_CHECK(page_is(*copy, 0, 0x41, tp.byte_offset));

        ASTIA_CHECK(read_word(*copy, 0, tp.byte_offset) == 0x300010);

        copy->release();
    }

    backing->release();
}

ASTIA_TEST(tls_clone_multi_page_copies_every_materialised_page) {
    init_world();

    auto* backing = phys_region::create_lazy(5);

    ASTIA_CHECK(backing != nullptr);

    if (backing == nullptr)
        return;

    for (astia::usz page = 0; page < 5; ++page) {
        fill_page(*backing, page, static_cast<astia::u8>(0x50 + page));
    }

    auto source = make_vma(*backing, 0x400000, 5, 0);

    astia::proc::tls_thread_pointer tp{};

    ASTIA_CHECK(
        astia::proc::locate_tls_thread_pointer(source, 0x400000 + 4 * page_bytes, tp));
    ASTIA_CHECK(tp.page.value == 4);
    ASTIA_CHECK(tp.byte_offset == 0);

    auto* copy = phys_region::create_lazy(source.pages);

    ASTIA_CHECK(copy != nullptr);

    if (copy != nullptr) {
        ASTIA_CHECK(astia::proc::clone_tls_image(source, *copy, tp, 0x500000));

        for (astia::usz page = 0; page < 5; ++page) {
            const astia::usz skip = page == tp.page.value ? tp.byte_offset : page_bytes;

            ASTIA_CHECK(page_is(*copy, page, static_cast<astia::u8>(0x50 + page), skip));
        }

        copy->release();
    }

    backing->release();
}

ASTIA_TEST(tls_clone_nonzero_region_page_copies_the_backing_subrange) {
    init_world();

    constexpr astia::usz backing_pages = 6;
    constexpr astia::usz region_page   = 2;
    constexpr astia::usz pages         = 3;

    auto* backing = phys_region::create_lazy(backing_pages);

    ASTIA_CHECK(backing != nullptr);

    if (backing == nullptr)
        return;

    for (astia::usz page = 0; page < backing_pages; ++page) {
        fill_page(*backing, page, static_cast<astia::u8>(0xa0 + page));
    }

    // The VMA covers backing pages 2..4.  The old arithmetic indexed the
    // backing with the VMA-relative page, so this is the regression case.
    auto source = make_vma(*backing, 0x600000, pages, region_page);

    astia::proc::tls_thread_pointer tp{};

    ASTIA_CHECK(
        astia::proc::locate_tls_thread_pointer(source, 0x600000 + page_bytes, tp));
    ASTIA_CHECK(tp.page.value == 1);
    ASTIA_CHECK(tp.byte_offset == 0);

    auto* copy = phys_region::create_lazy(source.pages);

    ASTIA_CHECK(copy != nullptr);

    if (copy != nullptr) {
        ASTIA_CHECK(astia::proc::clone_tls_image(source, *copy, tp, 0x700000));
        ASTIA_CHECK(copy->pages() == pages);
        ASTIA_CHECK(page_is(*copy, 0, 0xa2));
        ASTIA_CHECK(page_is(*copy, 1, 0xa3, tp.byte_offset));
        ASTIA_CHECK(page_is(*copy, 2, 0xa4));

        copy->release();
    }

    backing->release();
}

ASTIA_TEST(tls_clone_unaligned_thread_pointer_keeps_in_page_offset_and_alignment) {
    init_world();

    constexpr astia::u64 base   = 0x800000;
    constexpr astia::usz offset = page_bytes + 17;

    auto* backing = phys_region::create_lazy(2);

    ASTIA_CHECK(backing != nullptr);

    if (backing == nullptr)
        return;

    fill_page(*backing, 0, 0x11);
    fill_page(*backing, 1, 0x22);

    auto source = make_vma(*backing, base, 2, 0);

    astia::proc::tls_thread_pointer tp{};

    ASTIA_CHECK(astia::proc::locate_tls_thread_pointer(source, base + offset, tp));
    ASTIA_CHECK(tp.page.value == 1);
    ASTIA_CHECK(tp.byte_offset == 17);

    const astia::u64 destination_base = 0x900000;
    const astia::u64 fs_base          = destination_base + offset;

    auto* copy = phys_region::create_lazy(source.pages);

    ASTIA_CHECK(copy != nullptr);

    if (copy != nullptr) {
        ASTIA_CHECK(astia::proc::clone_tls_image(source, *copy, tp, fs_base));
        ASTIA_CHECK(page_is(*copy, 0, 0x11));
        ASTIA_CHECK(page_is(*copy, 1, 0x22, tp.byte_offset));

        ASTIA_CHECK(read_word(*copy, 1, tp.byte_offset) == fs_base);

        // The destination base is page-aligned, so the thread pointer keeps
        // the alignment its p_align gave it in the source image.
        ASTIA_CHECK(fs_base % 16 == (base + offset) % 16);

        copy->release();
    }

    backing->release();
}

ASTIA_TEST(tls_clone_materialises_an_untouched_thread_pointer_page) {
    init_world();

    auto* backing = phys_region::create_lazy(3);

    ASTIA_CHECK(backing != nullptr);

    if (backing == nullptr)
        return;

    fill_page(*backing, 0, 0x31);

    auto source = make_vma(*backing, 0xa00000, 3, 0);

    astia::proc::tls_thread_pointer tp{};

    ASTIA_CHECK(
        astia::proc::locate_tls_thread_pointer(source, 0xa00000 + 2 * page_bytes, tp));

    auto* copy = phys_region::create_lazy(source.pages);

    ASTIA_CHECK(copy != nullptr);

    if (copy != nullptr) {
        ASTIA_CHECK(
            astia::proc::clone_tls_image(source, *copy, tp, 0xb00000 + 2 * page_bytes));
        ASTIA_CHECK(page_is(*copy, 0, 0x31));

        astia::mm::phys_window window;

        ASTIA_CHECK(!copy->map_page(window, 1));
        ASTIA_CHECK(copy->map_page(window, 2));
        ASTIA_CHECK(page_is(*copy, 2, 0x00, 0));

        ASTIA_CHECK(read_word(*copy, 2, 0) == 0xb00000 + 2 * page_bytes);

        copy->release();
    }

    backing->release();
}

ASTIA_TEST(tls_clone_rejects_a_thread_pointer_outside_the_vma) {
    init_world();

    auto* backing = phys_region::create_lazy(1);

    ASTIA_CHECK(backing != nullptr);

    if (backing == nullptr)
        return;

    auto source = make_vma(*backing, 0xc00000, 1, 0);

    astia::proc::tls_thread_pointer tp{};

    ASTIA_CHECK(astia::proc::locate_tls_thread_pointer(source, source.base, tp));
    ASTIA_CHECK(tp.page.value == 0 && tp.byte_offset == 0);
    ASTIA_CHECK(!astia::proc::locate_tls_thread_pointer(source, source.end(), tp));
    ASTIA_CHECK(!astia::proc::locate_tls_thread_pointer(source, source.base - 1, tp));
    ASTIA_CHECK(!astia::proc::locate_tls_thread_pointer(source, source.end() + 1, tp));

    auto* copy = phys_region::create_lazy(source.pages);

    ASTIA_CHECK(copy != nullptr);

    if (copy != nullptr) {
        const astia::proc::tls_thread_pointer past{{1}, 0};

        ASTIA_CHECK(!astia::proc::clone_tls_image(source, *copy, past, 0xd00000));

        copy->release();
    }

    backing->release();
}
