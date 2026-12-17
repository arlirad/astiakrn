// Host tests for the shared MIPS TLB pair allocator.
//
// The allocator talks to hardware through a small backend interface, so a
// mock entry array exercises the bookkeeping without any MIPS hardware.
#include "test.hpp"
#include "tlb_pair.hpp"

namespace {
    using namespace astia;
    using namespace astia::arch::mips;

    constexpr u32 mock_entries = 8;

    tlb_entry mock_storage[mock_entries];
    u32       mock_count = mock_entries;

    bool mock_probe(u64 virtual_page, u32 asid, u32& index) {
        for (u32 i = 0; i < mock_count; ++i) {
            if (mock_storage[i].virtual_page == virtual_page &&
                mock_storage[i].asid == asid &&
                (mock_storage[i].even_valid || mock_storage[i].odd_valid)) {
                index = i;

                return true;
            }
        }

        return false;
    }

    tlb_entry mock_read(u32 index) {
        return mock_storage[index];
    }

    void mock_install(u32 index, const tlb_entry& value) {
        mock_storage[index] = value;
    }

    tlb_backend make_backend() {
        for (u32 i = 0; i < mock_entries; ++i) {
            mock_storage[i] = tlb_entry{};
        }

        return {mock_entries, mock_probe, mock_read, mock_install};
    }
} // namespace

ASTIA_TEST(tlb_pair_global_bit_survives_pair_upgrade) {
    tlb_pair_allocator pairs;

    ASTIA_CHECK(pairs.initialize(make_backend(), 0));
    ASTIA_CHECK(pairs.map_4k(0x40000000, 0x1000, 0, true));
    ASTIA_CHECK(pairs.map_4k(0x40001000, 0x2000, 0, false));

    u32 index = 0;

    ASTIA_CHECK(mock_probe(0x40000000, 0, index));
    ASTIA_CHECK(mock_storage[index].global);
    ASTIA_CHECK(mock_storage[index].even_valid);
    ASTIA_CHECK(mock_storage[index].odd_valid);
}

ASTIA_TEST(tlb_pair_purge_asid_covers_refill_entries) {
    tlb_pair_allocator pairs;

    ASTIA_CHECK(pairs.initialize(make_backend(), 0));

    // The refill path installs entries directly, outside the allocator's own
    // used set.
    mock_storage[3].virtual_page = 0x50000000;
    mock_storage[3].asid         = 7;
    mock_storage[3].even_valid   = true;

    pairs.purge_asid(7);

    ASTIA_CHECK(!mock_storage[3].even_valid);
}

ASTIA_TEST(tlb_pair_unmap_reports_only_mapped_half) {
    tlb_pair_allocator pairs;

    ASTIA_CHECK(pairs.initialize(make_backend(), 0));
    ASTIA_CHECK(pairs.map_4k(0x60000000, 0x3000, 0, false));

    ASTIA_CHECK(!pairs.unmap_4k(0x60001000, 0)); // odd half was never mapped
    ASTIA_CHECK(pairs.unmap_4k(0x60000000, 0));  // even half was
}
