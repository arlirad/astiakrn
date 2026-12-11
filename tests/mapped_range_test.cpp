#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/mapped_range.hpp>

#include "mm_arena.hpp"
#include "test.hpp"

ASTIA_TEST(mapped_range_default_is_invalid) {
    const astia::mm::mapped_range range;

    ASTIA_CHECK(!range.valid());
    ASTIA_CHECK(range.virt == nullptr);
    ASTIA_CHECK(range.phys == 0);
    ASTIA_CHECK(range.bytes == 0);
}

ASTIA_TEST(dma_buffer_reports_virt_and_phys_together) {
    astia_test::init_mm_world();

    astia::mm::dma_buffer buffer;

    ASTIA_CHECK(buffer.allocate(2, false));

    const astia::mm::mapped_range range = buffer.range();

    ASTIA_CHECK(range.valid());
    ASTIA_CHECK(range.virt == buffer.data());
    ASTIA_CHECK(range.phys == buffer.physical());
    ASTIA_CHECK(range.bytes == 2 * astia::mm::page_size);
    ASTIA_CHECK(range.as<astia::u8>() == buffer.data());

    // CPU writes through virt; a device would read the same memory at phys.
    *range.as<astia::u64>() = 0x1234;

    ASTIA_CHECK(*static_cast<astia::u64*>(buffer.data()) == 0x1234);

    buffer.release();
    ASTIA_CHECK(!buffer);
}
