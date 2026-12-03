#include "dl/dl.hpp"
#include "dl/dl_registry.hpp"
#include "dl/syscalls/dlmap_unwind.hpp"
#include "support/test.hpp"

namespace {
    using astia::mapper;
    using astia::dl::elf_segment_flag;
    using astia::dl::has;

    struct registry_owner {
        astia::u32 id = 0;
    };

    struct registry_binding {
        astia::u32 value = 0;
    };

    using registry_table =
        astia::dl::detail::row_table<registry_owner, registry_binding, 2, 1>;
} // namespace

ASTIA_TEST(dl_elf_flags_keep_the_elf_bit_order) {
    // PF_X = 1, PF_W = 2, PF_R = 4.  The ABI's PROT_* order is the reverse,
    // so these numbers are the guard against a silent mix-up.
    ASTIA_CHECK(static_cast<astia::u32>(elf_segment_flag::execute) == 1);
    ASTIA_CHECK(static_cast<astia::u32>(elf_segment_flag::write) == 2);
    ASTIA_CHECK(static_cast<astia::u32>(elf_segment_flag::read) == 4);
}

ASTIA_TEST(dl_elf_flags_round_trip_through_mapper) {
    for (astia::i64 raw = 0; raw <= 7; ++raw) {
        auto flags = mapper<elf_segment_flag>::from(raw);

        ASTIA_CHECK(flags);
        ASTIA_CHECK(static_cast<astia::i64>(flags.value) == raw);
    }

    ASTIA_CHECK(!mapper<elf_segment_flag>::from(-1));
    ASTIA_CHECK(!mapper<elf_segment_flag>::from(8));
}

ASTIA_TEST(dl_elf_flags_decompose) {
    auto flags = mapper<elf_segment_flag>::from(7);

    ASTIA_CHECK(flags);
    ASTIA_CHECK(has(flags.value, elf_segment_flag::read));
    ASTIA_CHECK(has(flags.value, elf_segment_flag::write));
    ASTIA_CHECK(has(flags.value, elf_segment_flag::execute));

    flags = mapper<elf_segment_flag>::from(5); // PF_R | PF_X: text

    ASTIA_CHECK(flags);
    ASTIA_CHECK(has(flags.value, elf_segment_flag::read));
    ASTIA_CHECK(!has(flags.value, elf_segment_flag::write));
    ASTIA_CHECK(has(flags.value, elf_segment_flag::execute));
}

ASTIA_TEST(dl_adopt_reuses_the_staging_row_when_the_table_is_full) {
    registry_table rows;
    registry_owner staging{1}, target{2}, other{3};

    auto* staged = rows.make(&staging);

    ASTIA_CHECK(staged != nullptr);

    staged->items[staged->count++] = registry_binding{42};

    auto* occupied = rows.make(&other);

    ASTIA_CHECK(occupied != nullptr);

    occupied->items[occupied->count++] = registry_binding{7};

    astia::u32 released = 0;

    const bool adopted =
        rows.adopt(&target, &staging, [&released](auto&) { ++released; });

    ASTIA_CHECK(adopted);
    ASTIA_CHECK(released == 0);
    ASTIA_CHECK(rows.find(&staging) == nullptr);

    auto* adopted_row = rows.find(&target);

    ASTIA_CHECK(adopted_row == staged);
    ASTIA_CHECK(adopted_row->count == 1);
    ASTIA_CHECK(adopted_row->items[0].value == 42);
}

ASTIA_TEST(dl_adopt_moves_the_staging_row_into_an_empty_target_row) {
    registry_table rows;
    registry_owner staging{1}, target{2};

    auto* staged = rows.make(&staging);

    ASTIA_CHECK(staged != nullptr);

    staged->items[staged->count++] = registry_binding{42};

    auto* destination = rows.make(&target);

    ASTIA_CHECK(destination != nullptr);
    ASTIA_CHECK(destination->count == 0);

    astia::u32 released = 0;

    const bool adopted =
        rows.adopt(&target, &staging, [&released](auto&) { ++released; });

    ASTIA_CHECK(adopted);
    ASTIA_CHECK(released == 0);
    ASTIA_CHECK(rows.find(&staging) == nullptr);

    auto* adopted_row = rows.find(&target);

    ASTIA_CHECK(adopted_row == destination);
    ASTIA_CHECK(adopted_row->count == 1);
    ASTIA_CHECK(adopted_row->items[0].value == 42);
}

ASTIA_TEST(dl_adopt_releases_the_staging_row_when_the_target_is_occupied) {
    registry_table rows;
    registry_owner staging{1}, target{2};

    auto* staged = rows.make(&staging);

    ASTIA_CHECK(staged != nullptr);

    staged->items[staged->count++] = registry_binding{42};

    auto* destination = rows.make(&target);

    ASTIA_CHECK(destination != nullptr);

    destination->items[destination->count++] = registry_binding{7};

    astia::u32 released = 0;

    const bool adopted =
        rows.adopt(&target, &staging, [&released](auto&) { ++released; });

    ASTIA_CHECK(!adopted);
    ASTIA_CHECK(released == 1);
    ASTIA_CHECK(rows.find(&staging) == nullptr);

    auto* retained = rows.find(&target);

    ASTIA_CHECK(retained == destination);
    ASTIA_CHECK(retained->count == 1);
    ASTIA_CHECK(retained->items[0].value == 7);
}

ASTIA_TEST(dl_adopt_replace_policy_releases_the_occupied_target_row) {
    registry_table rows;
    registry_owner staging{1}, target{2};

    auto* staged = rows.make(&staging);

    ASTIA_CHECK(staged != nullptr);

    staged->items[staged->count++] = registry_binding{42};

    auto* destination = rows.make(&target);

    ASTIA_CHECK(destination != nullptr);

    destination->items[destination->count++] = registry_binding{7};

    astia::u32 released = 0;

    const bool adopted = rows.adopt(
        &target, &staging, [&released](auto&) { ++released; },
        astia::dl::detail::adopt_policy::replace_occupied);

    ASTIA_CHECK(adopted);
    ASTIA_CHECK(released == 1);
    ASTIA_CHECK(rows.find(&staging) == nullptr);

    auto* adopted_row = rows.find(&target);

    ASTIA_CHECK(adopted_row == destination);
    ASTIA_CHECK(adopted_row->count == 1);
    ASTIA_CHECK(adopted_row->items[0].value == 42);
}

ASTIA_TEST(dl_adopt_replace_policy_clears_the_target_for_an_empty_staging_row) {
    registry_table rows;
    registry_owner staging{1}, target{2};

    ASTIA_CHECK(rows.make(&staging) != nullptr);

    auto* destination = rows.make(&target);

    ASTIA_CHECK(destination != nullptr);

    destination->items[destination->count++] = registry_binding{7};

    astia::u32 released = 0;

    const bool adopted = rows.adopt(
        &target, &staging, [&released](auto&) { ++released; },
        astia::dl::detail::adopt_policy::replace_occupied);

    ASTIA_CHECK(adopted);
    ASTIA_CHECK(released == 1);
    ASTIA_CHECK(rows.find(&target) == nullptr);
    ASTIA_CHECK(rows.find(&staging) != nullptr);
}

ASTIA_TEST(dlmap_result_copy_failure_unmaps_the_image) {
    constexpr astia::u64 base = 0x700000000000ull;

    astia::u64 unmapped = 0;
    astia::u32 unmaps   = 0;

    const bool published = astia::dl::syscalls::detail::copy_info_or_unmap(
        astia::span<astia::u8>{}, &base, base,
        [](astia::span<astia::u8>, const void*) { return false; },
        [&unmapped, &unmaps](astia::u64 value) {
            unmapped = value;

            ++unmaps;

            return true;
        });

    ASTIA_CHECK(!published);
    ASTIA_CHECK(unmaps == 1);
    ASTIA_CHECK(unmapped == base);
}

ASTIA_TEST(dlmap_result_copy_success_keeps_the_image) {
    constexpr astia::u64 value = 0x1122334455667788ull;
    astia::u8            destination[sizeof(value)]{};
    astia::u32           unmaps = 0;

    const bool published = astia::dl::syscalls::detail::copy_info_or_unmap(
        astia::span<astia::u8>(destination, sizeof destination), &value, 0x5000,
        [](astia::span<astia::u8> out, const void* source) {
            const auto* bytes = static_cast<const astia::u8*>(source);

            for (astia::usz i = 0; i < out.length(); ++i) {
                out[i] = bytes[i];
            }

            return true;
        },
        [&unmaps](astia::u64) {
            ++unmaps;

            return true;
        });

    ASTIA_CHECK(published);
    ASTIA_CHECK(unmaps == 0);

    astia::u64 copied = 0;

    for (astia::usz i = 0; i < sizeof copied; ++i) {
        reinterpret_cast<astia::u8*>(&copied)[i] = destination[i];
    }

    ASTIA_CHECK(copied == value);
}

ASTIA_TEST(dlmap_repeated_copy_failures_return_to_baseline) {
    constexpr astia::u64 baseline = 0x700000000000ull;
    constexpr astia::u64 stride   = 0x200000;

    astia::u64 next = baseline;
    astia::u32 live = 0;

    const auto map_image = [&next, &live] {
        const astia::u64 base = next;

        next += stride;

        ++live;

        return base;
    };

    const auto unmap_image = [&next, &live](astia::u64 base) {
        ASTIA_CHECK(base + stride == next);

        next = base;

        --live;

        return true;
    };

    for (astia::u32 attempt = 0; attempt < 32; ++attempt) {
        const astia::u64 base = map_image();

        const bool published = astia::dl::syscalls::detail::copy_info_or_unmap(
            astia::span<astia::u8>{}, &base, base,
            [](astia::span<astia::u8>, const void*) { return false; }, unmap_image);

        ASTIA_CHECK(!published);
        ASTIA_CHECK(live == 0);
    }

    ASTIA_CHECK(next == baseline);
}

ASTIA_TEST(dlmap_mapping_guard_unwinds_without_an_explicit_release) {
    astia::u64 unmapped = 0;
    astia::u32 unmaps   = 0;

    {
        astia::dl::syscalls::detail::mapping_guard guard(
            0x42, [&unmapped, &unmaps](astia::u64 base) {
                unmapped = base;

                ++unmaps;

                return true;
            });

        ASTIA_CHECK(unmaps == 0);
    }

    ASTIA_CHECK(unmaps == 1);
    ASTIA_CHECK(unmapped == 0x42);

    {
        astia::dl::syscalls::detail::mapping_guard guard(0x43, [&unmaps](astia::u64) {
            ++unmaps;

            return true;
        });

        guard.dismiss();
    }

    ASTIA_CHECK(unmaps == 1);
}
