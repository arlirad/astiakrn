// Host tests for the shared MIPS software page table.
//
// The table only needs a page allocator, so a static arena exercises it
// without MIPS hardware.
#include "page_table.hpp"
#include "test.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch::mips;

    constexpr u32 arena_pages = 4;

    alignas(4096) u8 arena[arena_pages * 4096];
    u32 next_page = 0;

    u64 allocate(void*, u32 pages) {
        if (next_page + pages > arena_pages)
            return 0;

        u8* page = arena + static_cast<usz>(next_page) * 4096;

        for (usz index = 0; index < static_cast<usz>(pages) * 4096; ++index) {
            page[index] = 0;
        }

        next_page += pages;

        return reinterpret_cast<u64>(page);
    }

    void reset_arena() {
        next_page = 0;
    }
} // namespace

ASTIA_TEST(page_table_protect_updates_flags_in_place) {
    reset_arena();

    page_table table;

    ASTIA_CHECK(table.create({nullptr, allocate, nullptr}));
    ASTIA_CHECK(table.map_4k(0x10000000, 0x20000000, pte_present | pte_writable));

    u64 physical = 0;
    u64 flags    = 0;

    ASTIA_CHECK(table.translate(0x10000000, physical, flags));
    ASTIA_CHECK(physical == 0x20000000);
    ASTIA_CHECK((flags & pte_writable) != 0);

    // Protect must keep the physical page and only change the flags.
    ASTIA_CHECK(table.protect(0x10000000, pte_present));
    ASTIA_CHECK(table.translate(0x10000000, physical, flags));
    ASTIA_CHECK(physical == 0x20000000);
    ASTIA_CHECK((flags & pte_writable) == 0);
}

ASTIA_TEST(page_table_protect_rejects_unmapped) {
    reset_arena();

    page_table table;

    ASTIA_CHECK(table.create({nullptr, allocate, nullptr}));

    // Nothing is mapped: the failure leaves no state behind because protect
    // never allocates or removes anything.
    ASTIA_CHECK(!table.protect(0x10000000, pte_present));
}

// The refill installs an entry only when it can satisfy the access.  A store
// on a present read-only (copy-on-write) PTE must be declined: a valid but
// clean EntryLo.D raises TLB modify on the retry, which re-enters the same
// refill forever.
ASTIA_TEST(pte_allows_access_requires_dirty_for_stores) {
    ASTIA_CHECK(pte_allows_access(pte_present | pte_writable, true));
    ASTIA_CHECK(pte_allows_access(pte_present | pte_writable, false));

    // CoW / read-only mapping: loads are fine, stores need the CoW break.
    ASTIA_CHECK(!pte_allows_access(pte_present, true));
    ASTIA_CHECK(pte_allows_access(pte_present, false));

    // Not mapped at all: neither access can proceed.
    ASTIA_CHECK(!pte_allows_access(pte_writable, true));
    ASTIA_CHECK(!pte_allows_access(pte_writable, false));
    ASTIA_CHECK(!pte_allows_access(0, false));
}
