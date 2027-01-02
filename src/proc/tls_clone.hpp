#pragma once

#include <astia/mm/phys_window.hpp>

#include "mmap_region.hpp"

namespace astia::proc {
    /// Two page-index spaces meet at a VMA, and they are not interchangeable:
    ///
    ///   * a VMA page index runs 0..vma.pages-1 and names a page of the
    ///     VMA's own user range.  A region created to back exactly that
    ///     range (a TLS clone, a CoW copy) is indexed the same way.
    ///   * a backing page index runs 0..vma.backing->pages()-1 and names a
    ///     page of the phys_region the VMA maps.
    ///
    /// `vma.region_page` is the first backing page the VMA covers, so it is
    /// nonzero whenever a split, trim, or shared file offset leaves the VMA
    /// on a subrange of its backing.  Convert with backing_page_of() and
    /// nowhere else: never add region_page to an index that is already a
    /// backing page, and never hand a backing page to a VMA-local region.
    struct vma_page_index {
        usz value = 0;
    };

    struct backing_page_index {
        usz value = 0;
    };

    /// backing page = vma.region_page + vma page.
    constexpr backing_page_index backing_page_of(const mmap_region& vma,
                                                 vma_page_index     page) {
        return {vma.region_page + page.value};
    }

    /// Where a thread pointer sits inside the VMA that holds it.  The page
    /// index is VMA-relative; the byte offset within that page survives a
    /// clone because the destination base is page-aligned.
    struct tls_thread_pointer {
        vma_page_index page        = {};
        usz            byte_offset = 0;
    };

    /// Locate `tls_tcb` in `source`.  The thread pointer may point at the
    /// first byte of the VMA, so page zero is a valid result; the end is
    /// exclusive.
    inline bool locate_tls_thread_pointer(const mmap_region& source, u64 tls_tcb,
                                          tls_thread_pointer& out) {
        if (tls_tcb < source.base || tls_tcb >= source.end())
            return false;

        const u64 delta = tls_tcb - source.base;
        const usz page  = static_cast<usz>(delta / mm::phys_region::frame_size);

        if (page >= source.pages)
            return false;

        out.page        = {page};
        out.byte_offset = static_cast<usz>(delta % mm::phys_region::frame_size);

        return true;
    }

    /// Copy `source`'s already-materialised pages into `copy`, which backs the
    /// same VMA-relative range, and write the new thread's self reference at
    /// `tp` inside `copy`.  `copy` must have source.pages pages.  A page that
    /// is unmaterialised in the source and is not the thread-pointer page
    /// stays demand-zero in the copy.
    inline bool clone_tls_image(const mmap_region& source, mm::phys_region& copy,
                                const tls_thread_pointer& tp, u64 fs_base) {
        if (source.backing == nullptr || copy.pages() != source.pages ||
            tp.page.value >= source.pages ||
            tp.byte_offset >= mm::phys_region::frame_size)
            return false;

        mm::phys_window source_window;
        mm::phys_window copy_window;

        for (usz index = 0; index < source.pages; ++index) {
            const vma_page_index     page    = {index};
            const backing_page_index backing = backing_page_of(source, page);

            const bool materialized =
                source.backing->page_base(backing.value) != mm::allocator::invalid_frame;

            if (!materialized && index != tp.page.value)
                continue;

            if (!copy.ensure_page(index, true))
                return false;

            if (materialized) {
                if (!copy.map_page(copy_window, index) ||
                    !source.backing->map_page(source_window, backing.value))
                    return false;

                __builtin_memcpy(copy_window.address(), source_window.address(),
                                 mm::phys_region::frame_size);
            }
        }

        if (!copy.map_page(copy_window, tp.page.value))
            return false;

        auto* page = static_cast<u8*>(copy_window.address());

        // The thread pointer is aligned to the image's p_align, which may be
        // smaller than a u64; write the self reference bytewise so the store
        // stays defined for an unaligned TP.
        __builtin_memcpy(page + tp.byte_offset, &fs_base, sizeof(fs_base));

        return true;
    }
} // namespace astia::proc
