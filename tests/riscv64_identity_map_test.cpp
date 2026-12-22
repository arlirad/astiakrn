// Host tests for the Sv39 bring-up identity map: gigapage alignment, the
// RAM-window bounds, and the partial final gigapage.

#include "../src/arch/riscv64/page_map.hpp"
#include "support/test.hpp"

namespace {
    using astia::u64;

    constexpr u64 pte_valid   = 1u << 0;
    constexpr u64 pte_read    = 1u << 1;
    constexpr u64 pte_write   = 1u << 2;
    constexpr u64 pte_execute = 1u << 3;

    // Sv39 PTE address field: PPN[2:0] in bits 53:10.
    constexpr u64 pte_address_mask = 0x003ffffffffffc00ull;

    constexpr u64 gigapage_size = 0x40000000ull;
    constexpr u64 megapage_size = 0x200000ull;

    constexpr u64 leaf_flags = pte_read | pte_write | pte_execute;

    u64 entry_physical(u64 entry) {
        return (entry & pte_address_mask) << 2;
    }

    bool is_leaf(u64 entry) {
        return (entry & pte_valid) != 0 && (entry & (pte_read | pte_execute)) != 0;
    }

    bool is_table(u64 entry) {
        return (entry & pte_valid) != 0 &&
               (entry & (pte_read | pte_write | pte_execute)) == 0;
    }

    ASTIA_TEST(riscv64_identity_map_partial_gigapage) {
        constexpr u64 ram_base = 0x80000000ull;
        constexpr u64 ram_size = 0x10000000ull; // 256 MiB

        ASTIA_CHECK(astia::arch::riscv64::page_map::enable_identity(ram_base, ram_size));

        u64* root = astia::arch::riscv64::page_map::root_table_entries();

        // Everything below RAM stays a device leaf.
        ASTIA_CHECK(is_leaf(root[0]));
        ASTIA_CHECK((root[0] & pte_execute) == 0);

        // The partly RAM-backed gigapage becomes a table, not a 1 GiB leaf.
        const u64 index = ram_base / gigapage_size;

        ASTIA_CHECK(is_table(root[index]));

        u64* tail = reinterpret_cast<u64*>(entry_physical(root[index]));

        ASTIA_CHECK(is_leaf(tail[0]));
        ASTIA_CHECK(entry_physical(tail[0]) == ram_base);

        constexpr u64 last_megapage = (ram_size / megapage_size) - 1;

        ASTIA_CHECK(is_leaf(tail[last_megapage]));
        ASTIA_CHECK(entry_physical(tail[last_megapage]) ==
                    ram_base + last_megapage * megapage_size);

        // The rest of the gigapage is not RAM and must stay unmapped.
        ASTIA_CHECK(tail[last_megapage + 1] == 0);
    }

    ASTIA_TEST(riscv64_map_gigapage_rejects_misalignment) {
        constexpr u64 address  = 100ull * gigapage_size;
        constexpr u64 physical = 0x100000000ull;
        constexpr u64 index    = 100;

        u64* root = astia::arch::riscv64::page_map::root_table_entries();

        ASTIA_CHECK(!astia::arch::riscv64::page_map::map_gigapage(
            address, physical + 0x1000, leaf_flags));
        ASTIA_CHECK(root[index] == 0);

        ASTIA_CHECK(!astia::arch::riscv64::page_map::map_gigapage(address + 0x1000,
                                                                  physical, leaf_flags));
        ASTIA_CHECK(root[index] == 0);

        ASTIA_CHECK(
            astia::arch::riscv64::page_map::map_gigapage(address, physical, leaf_flags));
        ASTIA_CHECK(is_leaf(root[index]));
        ASTIA_CHECK(entry_physical(root[index]) == physical);
    }

    ASTIA_TEST(riscv64_enable_identity_rejects_misaligned_base) {
        ASTIA_CHECK(!astia::arch::riscv64::page_map::enable_identity(
            0x80000000ull + 0x1000, 0x10000000ull));
    }

    ASTIA_TEST(riscv64_enable_identity_rejects_empty_window) {
        ASTIA_CHECK(!astia::arch::riscv64::page_map::enable_identity(0x80000000ull, 0));
    }

    ASTIA_TEST(riscv64_enable_identity_rejects_window_past_identity_half) {
        constexpr u64 identity_limit = 1ull << 38;

        ASTIA_CHECK(!astia::arch::riscv64::page_map::enable_identity(
            0x80000000ull, identity_limit - 0x80000000ull + gigapage_size));

        // ram_base + ram_size wraps u64.
        ASTIA_CHECK(!astia::arch::riscv64::page_map::enable_identity(
            0xffffffffc0000000ull, 0x80000000ull));
    }

    ASTIA_TEST(riscv64_enable_identity_maps_full_gigapage) {
        ASTIA_CHECK(astia::arch::riscv64::page_map::enable_identity(0x40000000ull,
                                                                    gigapage_size));

        u64* root = astia::arch::riscv64::page_map::root_table_entries();

        ASTIA_CHECK(is_leaf(root[1]));
        ASTIA_CHECK((root[1] & pte_execute) != 0);
        ASTIA_CHECK(entry_physical(root[1]) == 0x40000000ull);
    }

    ASTIA_TEST(riscv64_enable_identity_accepts_identity_limit) {
        constexpr u64 identity_limit = 1ull << 38;

        ASTIA_CHECK(astia::arch::riscv64::page_map::enable_identity(
            0x80000000ull, identity_limit - 0x80000000ull));
    }
} // namespace
