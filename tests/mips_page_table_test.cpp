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

// The walk indexes VA[30:12] only.  A wider address must be refused, not
// silently resolved to a different slot: VA and VA + 2/4 GiB share an index.
ASTIA_TEST(page_table_rejects_aliased_virtual_addresses) {
    reset_arena();

    page_table table;

    ASTIA_CHECK(table.create({nullptr, allocate, nullptr}));
    ASTIA_CHECK(table.map_4k(0x10000000, 0x20000000, pte_present | pte_writable));

    u64 physical = 0;
    u64 flags    = 0;

    ASTIA_CHECK(table.translate(0x10000000, physical, flags));
    ASTIA_CHECK(physical == 0x20000000);

    // Same L1/L2 index, 2 GiB and 4 GiB higher: no alias may resolve.
    ASTIA_CHECK(!table.translate(0x90000000, physical, flags));
    ASTIA_CHECK(!table.translate(0x110000000ull, physical, flags));

    // Neither may they mutate the real entry through the alias.
    ASTIA_CHECK(!table.protect(0x90000000, pte_present));
    ASTIA_CHECK(!table.unmap(0x90000000));

    ASTIA_CHECK(table.translate(0x10000000, physical, flags));
    ASTIA_CHECK(physical == 0x20000000);
    ASTIA_CHECK((flags & pte_writable) != 0);
}

ASTIA_TEST(page_table_indexes_only_the_documented_windows) {
    // USEG: the 2 GiB the table actually covers.
    ASTIA_CHECK(indexable(0));
    ASTIA_CHECK(indexable(0x7fffffffull));

    // KSEG0/KSEG1 are direct-mapped, KSEG3 is unused: never indexed here.
    ASTIA_CHECK(!indexable(0x80000000ull));
    ASTIA_CHECK(!indexable(0xbfffffffull));
    ASTIA_CHECK(!indexable(0xe0000000ull));

    // KSEG2 shares the index space by design (astiakrn#598), in both the
    // zero- and sign-extended form.
    ASTIA_CHECK(indexable(0xc0000000ull));
    ASTIA_CHECK(indexable(0xffffffffc0001000ull));

    // Anything wider than 32 bits would alias a USEG slot.
    ASTIA_CHECK(!indexable(0x100000000ull));
    ASTIA_CHECK(!indexable(0xffffffff80000000ull + 0x10000000ull));
}

// The 2 MiB walk fills a whole L2 table from the range base, so the range end
// must stay in the same indexed window as the base.
ASTIA_TEST(page_table_map_2m_keeps_the_range_end_indexed) {
    reset_arena();

    page_table table;

    ASTIA_CHECK(table.create({nullptr, allocate, nullptr}));

    // Last 2 MiB slot of USEG: base and end are both inside the window.
    ASTIA_CHECK(indexable(0x7fe00000ull));
    ASTIA_CHECK(indexable(0x7fe00000ull + 0x1fffffull));
    ASTIA_CHECK(!indexable(0x80000000ull));

    ASTIA_CHECK(table.map_2m(0x7fe00000, 0x200000, pte_present | pte_writable));

    u64 physical = 0;
    u64 flags    = 0;

    ASTIA_CHECK(table.translate(0x7fe00000, physical, flags));
    ASTIA_CHECK(physical == 0x200000);
    ASTIA_CHECK(table.translate(0x7fffffffull, physical, flags));
    ASTIA_CHECK(physical == 0x3fffffull);
}
