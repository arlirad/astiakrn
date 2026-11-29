#include <astia/arch/page_map.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/memory_map.hpp>

#include "../src/proc/process.hpp"
#include "arena.hpp"
#include "support/test.hpp"

#include <atomic>
#include <thread>

namespace {
    using astia::proc::map_flags;
    using astia::proc::map_protection;

    constexpr map_protection read_write = map_protection::read | map_protection::write;

    bool fake_map(astia::u64, astia::u64) {
        return true;
    }

    void init_world() {
        astia_test::map_arena();

        static bool ready = false;
        if (ready)
            return;

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);

        static astia::u8 region[1024 * 1024];

        astia::mm::heap::configure(region, sizeof(region), fake_map);
        astia::mm::heap::init();

        ready = true;
    }

    template <typename Storage, typename MapStorage>
    astia::proc::process* make_process(Storage& storage, MapStorage& map_storage) {
        auto* native = ::new (static_cast<void*>(&map_storage))
            astia::arch::page_map(astia::arch::page_map::create());
        auto space = astia::mm::address_space::view(native);

        auto* p = ::new (static_cast<void*>(&storage)) astia::proc::process(
            astia::pid_from_raw(1), astia::pid_from_raw(0), "mmap-test");

        p->memory_space() = static_cast<astia::mm::address_space&&>(space);

        return p;
    }
} // namespace

ASTIA_TEST(process_mmap_protect_write_fault) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 base = p->map_anonymous(0, mm::phys_region::frame_size, read_write,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    ASTIA_CHECK(p->protect(base, mm::phys_region::frame_size, map_protection::read) == 0);
    ASTIA_CHECK(!p->memory_space().writable(base));

    ASTIA_CHECK(!p->cow_fault(base, true));
    ASTIA_CHECK(!p->memory_space().writable(base));
}

ASTIA_TEST(process_mmap_protect_write_fault_interleaved) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    constexpr usz pages = 512;
    const u64     bytes = pages * mm::phys_region::frame_size;
    const u64     base =
        p->map_anonymous(0, bytes, read_write, map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    std::atomic<bool> stop{false};
    std::atomic<u64>  faults{0};

    std::thread worker([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            if (p->cow_fault(base, true))
                faults.fetch_add(1, std::memory_order_relaxed);
        }
    });

    while (faults.load(std::memory_order_relaxed) == 0) {
        std::this_thread::yield();
    }

    for (usz round = 0; round < 8; ++round) {
        ASTIA_CHECK(p->protect(base, bytes, map_protection::read) == 0);
        ASTIA_CHECK(!p->memory_space().writable(base));
        ASTIA_CHECK(p->protect(base, bytes, read_write) == 0);
    }

    ASTIA_CHECK(p->protect(base, bytes, map_protection::read) == 0);

    stop.store(true, std::memory_order_relaxed);
    worker.join();

    ASTIA_CHECK(!p->memory_space().writable(base));
    ASTIA_CHECK(!p->cow_fault(base, true));
}

ASTIA_TEST(process_mmap_rlimit_as_blocks_mapping_growth) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;

    ASTIA_CHECK(p->set_rlimit(RLIMIT_AS, astia_rlimit{page, page}) == 0);

    constexpr u64 enomem = static_cast<u64>(-static_cast<i64>(ENOMEM));

    ASTIA_CHECK(p->map_anonymous(0, 2 * page, read_write,
                                 map_flags::priv | map_flags::anonymous) == enomem);

    const u64 base =
        p->map_anonymous(0, page, read_write, map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);
    ASTIA_CHECK(p->map_anonymous(0, page, read_write,
                                 map_flags::priv | map_flags::anonymous) == enomem);
}
