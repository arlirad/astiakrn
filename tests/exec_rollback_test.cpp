#include <astia/arch/page_map.hpp>

#include <astia/elf.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../src/dl/dl_registry.hpp"
#include "../src/proc/exec_rollback.hpp"
#include "../src/proc/process.hpp"
#include "support/arena.hpp"
#include "support/test.hpp"

using astia::operator""_mib;

extern unsigned char fixture_plain_blob[];
extern unsigned int  fixture_plain_blob_len;

namespace astia::arch {
    page_map* kernel_page_map() {
        static page_map* map = nullptr;
        if (map == nullptr)
            map = new page_map(page_map::create(nullptr));

        return map;
    }
}

namespace {
    struct state {
        astia::mm::address_space space;
        astia::u64               region_frames   = 0;
        astia::u32               unmaps          = 0;
        astia::u32               frame_releases  = 0;
        astia::u32               region_releases = 0;
        astia::u32               cleanups        = 0;
        astia::u32               discards        = 0;
        astia::u64               last_address    = 0;
        astia::usz               last_pages      = 0;
    };

    bool map_any(astia::u64, astia::u64) {
        return true;
    }

    void init_frames() {
        astia_test::map_arena();

        static bool ready = false;
        if (!ready) {
            astia::mm::memory_map map;

            map.add(astia_test::arena_base, astia_test::arena_size,
                    astia::mm::memory_type::usable);
            astia::mm::kernel_frames().init(map);

            static astia::u8 heap_region[1_mib];

            astia::mm::heap::configure(heap_region, sizeof heap_region, map_any);
            astia::mm::heap::init();

            ready = true;
        }
    }

    void unmap(void* context, astia::u64 address, astia::usz pages) {
        auto& value = *static_cast<state*>(context);

        for (astia::usz i = 0; i < pages; ++i) {
            ASTIA_CHECK(value.space.unmap(address + i * astia::mm::page_size));
        }

        value.last_address = address;
        value.last_pages   = pages;
        value.unmaps += static_cast<astia::u32>(pages);
    }

    void release_frames(void* context, astia::u64 frames, astia::u64 pages) {
        auto& value = *static_cast<state*>(context);

        for (astia::usz i = 0; i < value.last_pages; ++i) {
            ASTIA_CHECK(
                value.space.translate(value.last_address + i * astia::mm::page_size) ==
                astia::mm::address_space::invalid);
        }

        astia::mm::kernel_frames().release(frames, pages);
        ++value.frame_releases;
    }

    void release_region(void* context) {
        auto& value = *static_cast<state*>(context);

        for (astia::usz i = 0; i < value.last_pages; ++i) {
            ASTIA_CHECK(
                value.space.translate(value.last_address + i * astia::mm::page_size) ==
                astia::mm::address_space::invalid);
        }

        astia::mm::kernel_frames().release(value.region_frames, 2);
        ++value.region_releases;
    }

    void cleanup(void* context) {
        auto& value = *static_cast<state*>(context);

        ++value.cleanups;
    }

    void discard(void* context) {
        auto& value = *static_cast<state*>(context);

        ++value.discards;
    }

    void map_two_pages(state& value, astia::u64 address, astia::u64 frames) {
        const auto flags = astia::mm::mapping_flags::present |
                           astia::mm::mapping_flags::writable |
                           astia::mm::mapping_flags::user;

        ASTIA_CHECK(value.space.map_4k(address, frames, flags));
        ASTIA_CHECK(value.space.map_4k(address + astia::mm::page_size,
                                       frames + astia::mm::page_size, flags));
        ASTIA_CHECK(value.space.translate(address) == frames);
        ASTIA_CHECK(value.space.translate(address + astia::mm::page_size) ==
                    frames + astia::mm::page_size);
    }

    template <typename Storage, typename MapStorage>
    astia::proc::process* make_process(Storage& storage, MapStorage& map_storage) {
        auto* native = ::new (static_cast<void*>(&map_storage))
            astia::arch::page_map(astia::arch::page_map::create());
        auto space = astia::mm::address_space::view(native);

        auto* value = ::new (static_cast<void*>(&storage)) astia::proc::process(
            astia::pid_from_raw(1), astia::pid_from_raw(0), "exec-test");

        value->memory_space() = static_cast<astia::mm::address_space&&>(space);

        return value;
    }

    constexpr auto read_write =
        astia::proc::map_protection::read | astia::proc::map_protection::write;

    astia::u64 map_sentinel(astia::proc::process& owner) {
        return owner.map_anonymous(0, astia::mm::phys_region::frame_size, read_write,
                                   astia::proc::map_flags::priv |
                                       astia::proc::map_flags::anonymous);
    }

    astia::usz frame_baseline() {
        return astia::mm::kernel_frames().available_frames();
    }

    void check_old_image_intact(astia::proc::process& owner, astia::u64 sentinel,
                                astia::u64 sentinel_phys, astia::usz frames) {
        ASTIA_CHECK(owner.memory_space().attached());
        ASTIA_CHECK(owner.memory_space().translate(sentinel) == sentinel_phys);
        ASTIA_CHECK(astia::mm::kernel_frames().available_frames() == frames);
    }

    void check_old_image_replaced(astia::proc::process& owner, astia::u64 sentinel) {
        ASTIA_CHECK(owner.memory_space().attached());
        ASTIA_CHECK(owner.memory_space().translate(sentinel) ==
                    astia::mm::address_space::invalid);
        ASTIA_CHECK(owner.exec_image().entry != 0);
    }

    astia::usz exec_with_malformed_image(astia::proc::process& owner) {
        static const astia::u8 bytes[]{0x7f, 'E', 'L', 'F', 1, 2, 3, 4};
        char*                  argv[]{(char*) "exec-test", nullptr};
        astia::u64             entry = 0;
        astia::u64             stack = 0;

        ASTIA_CHECK(
            !owner.exec_user_image(bytes, sizeof bytes, argv, nullptr, &entry, &stack));

        return frame_baseline();
    }

    astia::usz exec_with_oversized_arguments(astia::proc::process& owner) {
        constexpr astia::usz entries = 128;

        static char arguments[entries][astia::proc::max_spawn_string_bytes + 1];

        char* argv[entries + 2]{};

        argv[0] = (char*) "exec-test";

        for (astia::usz i = 0; i < entries; ++i) {
            for (astia::usz byte = 0; byte < astia::proc::max_spawn_string_bytes;
                 ++byte) {
                arguments[i][byte] = 'a';
            }

            arguments[i][astia::proc::max_spawn_string_bytes] = '\0';
            argv[i + 1]                                       = arguments[i];
        }

        astia::u64 entry = 0;
        astia::u64 stack = 0;

        ASTIA_CHECK(!owner.exec_user_image(fixture_plain_blob, fixture_plain_blob_len,
                                           argv, nullptr, &entry, &stack));

        return frame_baseline();
    }
} // namespace

ASTIA_TEST(exec_rollback_sync_path_clears_real_page_table_before_release) {
    init_frames();

    state value{astia::mm::address_space::create()};

    ASTIA_CHECK(value.space.valid());

    const astia::u64 frames = astia::mm::kernel_frames().alloc(2);

    ASTIA_CHECK(frames != astia::mm::frame_allocator::invalid_frame);
    map_two_pages(value, 0x400000, frames);

    bool mapped = true;
    bool used   = true;

    astia::proc::detail::rollback_mapping_entry entry{0x400000, 2,     frames, nullptr,
                                                      &mapped,  &used, true};

    astia::proc::detail::rollback_image_transaction(
        &value, &entry, 1, unmap, release_frames, release_region, cleanup, discard);
    ASTIA_CHECK(value.space.translate(0x400000) == astia::mm::address_space::invalid);
    ASTIA_CHECK(value.space.translate(0x401000) == astia::mm::address_space::invalid);
    ASTIA_CHECK(value.unmaps == 2);
    ASTIA_CHECK(value.frame_releases == 1);
    ASTIA_CHECK(value.region_releases == 0);
    ASTIA_CHECK(!mapped);
    ASTIA_CHECK(!used && value.cleanups == 1 && value.discards == 1);
}

ASTIA_TEST(exec_rollback_stream_path_clears_real_page_table_before_region_release) {
    init_frames();

    state value{astia::mm::address_space::create()};

    ASTIA_CHECK(value.space.valid());

    value.region_frames = astia::mm::kernel_frames().alloc(2);

    ASTIA_CHECK(value.region_frames != astia::mm::frame_allocator::invalid_frame);
    map_two_pages(value, 0x500000, value.region_frames);

    bool mapped = true;
    bool used   = false;

    astia::proc::detail::rollback_mapping_entry entry{0x500000, 2,     0,   &value,
                                                      &mapped,  &used, true};

    astia::proc::detail::rollback_image_transaction(
        &value, &entry, 1, unmap, release_frames, release_region, cleanup, discard);
    ASTIA_CHECK(value.space.translate(0x500000) == astia::mm::address_space::invalid);
    ASTIA_CHECK(value.space.translate(0x501000) == astia::mm::address_space::invalid);
    ASTIA_CHECK(value.unmaps == 2);
    ASTIA_CHECK(value.frame_releases == 0);
    ASTIA_CHECK(value.region_releases == 1);
    ASTIA_CHECK(!mapped);
    ASTIA_CHECK(!used && value.cleanups == 1 && value.discards == 1);
}

ASTIA_TEST(exec_rollback_multi_entry_is_idempotent) {
    init_frames();

    state value{astia::mm::address_space::create()};

    ASTIA_CHECK(value.space.valid());

    const astia::u64 first  = astia::mm::kernel_frames().alloc(2);
    const astia::u64 second = astia::mm::kernel_frames().alloc(2);

    ASTIA_CHECK(first != astia::mm::frame_allocator::invalid_frame);
    ASTIA_CHECK(second != astia::mm::frame_allocator::invalid_frame);
    map_two_pages(value, 0x600000, first);
    map_two_pages(value, 0x700000, second);

    value.region_frames = first;

    bool mapped[2] = {true, true};
    bool used[2]   = {false, true};

    astia::proc::detail::rollback_mapping_entry entries[2]{
        {0x600000, 2, first, &value, &mapped[0], &used[0], true},
        {0x700000, 2, second, nullptr, &mapped[1], &used[1], true},
    };

    astia::proc::detail::rollback_image_transaction(
        &value, entries, 2, unmap, release_frames, release_region, cleanup, discard);
    astia::proc::detail::rollback_registered_mappings(&value, entries, 2, unmap,
                                                      release_frames, release_region);
    ASTIA_CHECK(value.unmaps == 4);
    ASTIA_CHECK(value.frame_releases == 1);
    ASTIA_CHECK(!mapped[0] && !mapped[1]);
    ASTIA_CHECK(!used[0] && !used[1]);
    ASTIA_CHECK(value.region_releases == 1);
    ASTIA_CHECK(value.cleanups == 1 && value.discards == 1);
    ASTIA_CHECK(value.space.translate(0x600000) == astia::mm::address_space::invalid);
    ASTIA_CHECK(value.space.translate(0x700000) == astia::mm::address_space::invalid);
}

ASTIA_TEST(exec_failure_keeps_old_image_and_frames) {
    init_frames();

    alignas(
        astia::proc::process) static unsigned char storage[sizeof(astia::proc::process)];
    alignas(astia::arch::page_map) static unsigned char
                map_storage[sizeof(astia::arch::page_map)];
    auto* const p = make_process(storage, map_storage);

    const astia::u64 sentinel      = map_sentinel(*p);
    const astia::u64 sentinel_phys = p->memory_space().translate(sentinel);

    ASTIA_CHECK(sentinel != 0 && sentinel_phys != astia::mm::address_space::invalid);

    const astia::usz frames = frame_baseline();

    ASTIA_CHECK(exec_with_malformed_image(*p) == frames);
    check_old_image_intact(*p, sentinel, sentinel_phys, frames);

    ASTIA_CHECK(exec_with_oversized_arguments(*p) == frames);
    check_old_image_intact(*p, sentinel, sentinel_phys, frames);
}

ASTIA_TEST(exec_success_swaps_the_old_image) {
    init_frames();

    alignas(
        astia::proc::process) static unsigned char storage[sizeof(astia::proc::process)];
    alignas(astia::arch::page_map) static unsigned char
                map_storage[sizeof(astia::arch::page_map)];
    auto* const p = make_process(storage, map_storage);

    const astia::u64 sentinel = map_sentinel(*p);

    char*      argv[]{(char*) "exec-test", nullptr};
    astia::u64 entry = 0;
    astia::u64 stack = 0;

    ASTIA_CHECK(p->exec_user_image(fixture_plain_blob, fixture_plain_blob_len, argv,
                                   nullptr, &entry, &stack));
    ASTIA_CHECK(entry != 0);
    ASTIA_CHECK(stack != 0);
    check_old_image_replaced(*p, sentinel);
}

ASTIA_TEST(exec_repeated_failures_do_not_leak_frames) {
    init_frames();

    alignas(
        astia::proc::process) static unsigned char storage[sizeof(astia::proc::process)];
    alignas(astia::arch::page_map) static unsigned char
                map_storage[sizeof(astia::arch::page_map)];
    auto* const p = make_process(storage, map_storage);

    const astia::u64 sentinel      = map_sentinel(*p);
    const astia::u64 sentinel_phys = p->memory_space().translate(sentinel);
    const astia::usz frames        = frame_baseline();

    for (astia::u32 round = 0; round < 64; ++round) {
        ASTIA_CHECK(exec_with_malformed_image(*p) == frames);
        ASTIA_CHECK(exec_with_oversized_arguments(*p) == frames);
    }

    check_old_image_intact(*p, sentinel, sentinel_phys, frames);
}

namespace {
    struct binding_probe {
        astia::u32 value = 0;
    };

    struct binding_owner {
        astia::u32 id = 0;
    };
} // namespace

ASTIA_TEST(exec_binding_adopt_is_transactional) {
    astia::dl::detail::row_table<binding_owner, binding_probe, 4, 2> rows;

    binding_owner target, staging;
    auto*         source      = rows.make(&staging);
    auto*         destination = rows.make(&target);

    ASTIA_CHECK(source != nullptr && destination != nullptr);

    source->items[0]      = binding_probe{0x2222};
    source->count         = 1;
    destination->items[0] = binding_probe{0x1111};
    destination->count    = 1;

    astia::u32 released = 0;

    ASTIA_CHECK(rows.adopt(
        &target, &staging, [&](auto& row) { released = row.items[0].value; },
        astia::dl::detail::adopt_policy::replace_occupied));
    ASTIA_CHECK(released == 0x1111);
    ASTIA_CHECK(rows.find(&target)->count == 1);
    ASTIA_CHECK(rows.find(&target)->items[0].value == 0x2222);
    ASTIA_CHECK(rows.find(&staging) == nullptr);

    auto* again = rows.make(&staging);

    ASTIA_CHECK(again != nullptr);
    ASTIA_CHECK(rows.adopt(
        &target, &staging, [&](auto& row) { released = row.items[0].value; },
        astia::dl::detail::adopt_policy::replace_occupied));
    ASTIA_CHECK(released == 0x2222);
    ASTIA_CHECK(rows.find(&target) == nullptr);
}
