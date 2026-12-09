#include <astia/common.hpp>

#include "support/test.hpp"

using namespace astia;

static_assert(sizeof(astia::paddr_t) == sizeof(astia::u64));
static_assert(sizeof(astia::vaddr_t) == sizeof(astia::u64));
static_assert(1_b == 1);
static_assert(4_kib == 4096);
static_assert(2_mib == 2 * 1024 * 1024);
static_assert(1_gib == 1024ull * 1024 * 1024);
static_assert(1_tib == 1024ull * 1024 * 1024 * 1024);
static_assert(1_pib == 1024ull * 1024 * 1024 * 1024 * 1024);
static_assert(1_eib == astia::wide_bytes_t{1} << 60);
static_assert(1_zib == astia::wide_bytes_t{1} << 70);
static_assert(1_yib == astia::wide_bytes_t{1} << 80);

static_assert(astia::nanoseconds_per_millisecond ==
              1000ull * astia::nanoseconds_per_microsecond);
static_assert(astia::microseconds_per_second ==
              astia::milliseconds_per_second * astia::microseconds_per_millisecond);
static_assert(astia::nanoseconds_per_second ==
              astia::milliseconds_per_second * astia::nanoseconds_per_millisecond);
static_assert(astia::nanoseconds_per_minute == 60ull * astia::nanoseconds_per_second);
static_assert(astia::nanoseconds_per_day ==
              24ull * 60ull * 60ull * astia::nanoseconds_per_second);

static_assert(1_ns == 1);
static_assert(1_us == astia::nanoseconds_per_microsecond);
static_assert(1_ms == astia::nanoseconds_per_millisecond);
static_assert(1_s == astia::nanoseconds_per_second);
static_assert(1_min == astia::nanoseconds_per_minute);
static_assert(1_h == astia::nanoseconds_per_hour);
static_assert(1_day == astia::nanoseconds_per_day);

ASTIA_TEST(common_type_vocabulary) {
    const astia::bytes_t  bytes           = 16_kib;
    const astia::count_t  count           = 3;
    const astia::offset_t offset          = 2_b;
    const astia::paddr_t  physical        = 0x1000;
    const astia::vaddr_t  virtual_address = 0xffff800000001000ull;

    ASTIA_CHECK(bytes == 16 * 1024);
    ASTIA_CHECK(count == 3);
    ASTIA_CHECK(offset == 2);
    ASTIA_CHECK(physical != virtual_address);
}
