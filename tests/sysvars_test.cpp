#include <astia/atomic.hpp>
#include <astia/sysvars.hpp>

#include "test.hpp"

namespace {
    using astia::atomic;
    using astia::span;
    using astia::u32;
    using astia::u64;
    using astia::usz;
    using astia::sysvars::find;
    using astia::sysvars::kind;
} // namespace

ASTIA_TEST(sysvars_u32_round_trip) {
    atomic<u32> value{60};

    ASTIA_CHECK(astia::sysvars::register_u32("test.u32", &value, 0644, 7, 9));

    auto entry = find("test.u32");

    ASTIA_CHECK(entry);
    ASTIA_CHECK(entry.value.type == kind::u32);
    ASTIA_CHECK(entry.value.mode == 0644);
    ASTIA_CHECK(entry.value.uid == 7);
    ASTIA_CHECK(entry.value.gid == 9);
    ASTIA_CHECK(entry.value.storage == &value);
    ASTIA_CHECK(entry.value.capacity == 0);
    ASTIA_CHECK(astia::sysvars::value_size(entry.value) == 4);

    u64 loaded = 0;

    ASTIA_CHECK(astia::sysvars::load(entry.value, loaded));
    ASTIA_CHECK(loaded == 60);

    ASTIA_CHECK(astia::sysvars::store(entry.value, 120));
    ASTIA_CHECK(value.load() == 120);

    ASTIA_CHECK(astia::sysvars::load(entry.value, loaded));
    ASTIA_CHECK(loaded == 120);

    // A u32 leaf rejects a value that does not fit and leaves storage alone.
    ASTIA_CHECK(!astia::sysvars::store(entry.value, 0x100000000ull));
    ASTIA_CHECK(value.load() == 120);
}

ASTIA_TEST(sysvars_u64_round_trip) {
    atomic<u64> value{0x1122334455667788ull};

    ASTIA_CHECK(astia::sysvars::register_u64("test.u64", &value));

    auto entry = find("test.u64");

    ASTIA_CHECK(entry);
    ASTIA_CHECK(entry.value.type == kind::u64);
    ASTIA_CHECK(entry.value.mode == 0644);
    ASTIA_CHECK(astia::sysvars::value_size(entry.value) == 8);

    u64 loaded = 0;

    ASTIA_CHECK(astia::sysvars::load(entry.value, loaded));
    ASTIA_CHECK(loaded == 0x1122334455667788ull);

    ASTIA_CHECK(astia::sysvars::store(entry.value, 42));
    ASTIA_CHECK(value.load() == 42);
}

ASTIA_TEST(sysvars_bool_normalizes) {
    atomic<bool> value{false};

    ASTIA_CHECK(astia::sysvars::register_bool("test.bool", &value, 0600));

    auto entry = find("test.bool");

    ASTIA_CHECK(entry);
    ASTIA_CHECK(entry.value.type == kind::boolean);
    ASTIA_CHECK(astia::sysvars::value_size(entry.value) == 1);

    ASTIA_CHECK(astia::sysvars::store(entry.value, 5));
    ASTIA_CHECK(value.load());

    u64 loaded = 0;

    ASTIA_CHECK(astia::sysvars::load(entry.value, loaded));
    ASTIA_CHECK(loaded == 1);

    ASTIA_CHECK(astia::sysvars::store(entry.value, 0));
    ASTIA_CHECK(!value.load());
}

ASTIA_TEST(sysvars_string_round_trip) {
    char buffer[16]{};

    ASTIA_CHECK(
        astia::sysvars::register_string("test.string", buffer, sizeof buffer, 0644));

    auto entry = find("test.string");

    ASTIA_CHECK(entry);
    ASTIA_CHECK(entry.value.type == kind::string);
    ASTIA_CHECK(entry.value.capacity == sizeof buffer);
    ASTIA_CHECK(astia::sysvars::value_size(entry.value) == 1);

    const char text[] = "astia";
    ASTIA_CHECK(astia::sysvars::store_string(entry.value, span<const char>(text, 5)));
    ASTIA_CHECK(buffer[5] == '\0');
    ASTIA_CHECK(astia::sysvars::value_size(entry.value) == 6);

    char out[16]{};
    usz  length = 0;

    ASTIA_CHECK(
        astia::sysvars::load_string(entry.value, span<char>(out, sizeof out), length));
    ASTIA_CHECK(length == 5);
    ASTIA_CHECK(out[0] == 'a' && out[4] == 'a' && out[5] == '\0');

    // Too small an output span is a clean failure, not a truncation.
    char small[4]{};
    ASTIA_CHECK(!astia::sysvars::load_string(entry.value, span<char>(small, sizeof small),
                                             length));

    // A value that does not leave room for the terminator is rejected, and
    // the stored value survives.
    const char long_text[] = "0123456789abcdef";
    ASTIA_CHECK(!astia::sysvars::store_string(
        entry.value, span<const char>(long_text, sizeof long_text)));
    ASTIA_CHECK(
        astia::sysvars::load_string(entry.value, span<char>(out, sizeof out), length));
    ASTIA_CHECK(length == 5);

    // Scalar accessors refuse string leaves.
    u64 loaded = 0;
    ASTIA_CHECK(!astia::sysvars::load(entry.value, loaded));
    ASTIA_CHECK(!astia::sysvars::store(entry.value, 1));
}

ASTIA_TEST(sysvars_rejects_duplicate_and_invalid_registrations) {
    atomic<u32> first{1};
    atomic<u32> second{2};

    ASTIA_CHECK(astia::sysvars::register_u32("test.duplicate", &first));

    const u32 before = astia::sysvars::count();

    ASTIA_CHECK(!astia::sysvars::register_u32("test.duplicate", &second));
    ASTIA_CHECK(astia::sysvars::count() == before);

    auto entry = find("test.duplicate");

    ASTIA_CHECK(entry);
    ASTIA_CHECK(entry.value.storage == &first);

    // Null, empty and over-long paths.
    ASTIA_CHECK(!astia::sysvars::register_u32(nullptr, &first));
    ASTIA_CHECK(!astia::sysvars::register_u32("", &first));

    char long_path[astia::sysvars::path_capacity + 1]{};

    for (usz i = 0; i < astia::sysvars::path_capacity; ++i)
        long_path[i] = 'a';

    ASTIA_CHECK(!astia::sysvars::register_u32(long_path, &first));
    ASTIA_CHECK(!find(long_path));

    // The longest accepted path is one byte shorter.
    long_path[astia::sysvars::path_capacity - 1] = '\0';
    ASTIA_CHECK(astia::sysvars::register_u32(long_path, &first));

    // String capacities outside [2, max] are rejected.
    char buffer[4]{};

    ASTIA_CHECK(!astia::sysvars::register_string("test.bad.zero", buffer, 0));
    ASTIA_CHECK(!astia::sysvars::register_string("test.bad.one", buffer, 1));
    ASTIA_CHECK(!astia::sysvars::register_string(
        "test.bad.max", buffer, astia::sysvars::string_capacity_max + 1));
    ASTIA_CHECK(astia::sysvars::register_string("test.good", buffer, sizeof buffer));
}

ASTIA_TEST(sysvars_find_is_exact) {
    atomic<u32> value{0};

    ASTIA_CHECK(astia::sysvars::register_u32("test.exact", &value));

    ASTIA_CHECK(find("test.exact"));
    ASTIA_CHECK(!find("test.exac"));
    ASTIA_CHECK(!find("test.exactt"));
    ASTIA_CHECK(!find("TEST.EXACT"));
    ASTIA_CHECK(!find("test.exact.extra"));
    ASTIA_CHECK(!find("test.unknown"));
    ASTIA_CHECK(!find(nullptr));
    ASTIA_CHECK(!find(""));
}

ASTIA_TEST(sysvars_mode_is_masked) {
    atomic<u32> value{0};

    ASTIA_CHECK(astia::sysvars::register_u32("test.masked", &value, 0xffff));

    auto entry = find("test.masked");

    ASTIA_CHECK(entry);
    ASTIA_CHECK(entry.value.mode == 07777);
}
