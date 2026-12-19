#include <astia/arch/page_map.hpp>
#include <astia/fs.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/memory_map.hpp>
#include <astia/mm/share.hpp>
#include <astia/proc/user_layout.hpp>
#include <astia/resource_limits.hpp>

#include "../src/ipc/pipe.hpp"
#include "../src/proc/process.hpp"
#include "arena.hpp"
#include "support/test.hpp"

using astia::operator""_mib;

namespace astia::fs {
    u32 open_file::poll(u32 events) const {
        if (!_parent)
            return POLLNVAL;

        auto contract = _parent->as_pollable();
        if (contract)
            return contract->poll(events, _flags);

        return 0;
    }
} // namespace astia::fs

namespace {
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

        static astia::u8 region[1_mib];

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
            astia::pid_from_raw(1), astia::pid_from_raw(0), "pipe-fork-test");

        p->memory_space() = static_cast<astia::mm::address_space&&>(space);

        return p;
    }
} // namespace

ASTIA_TEST(pipe_fork_inherited_writer_keeps_reader_from_hangup) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  parent_storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char parent_map[sizeof(arch::page_map)];
    alignas(proc::process) static unsigned char  child_storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char child_map[sizeof(arch::page_map)];

    auto* parent = make_process(parent_storage, parent_map);
    auto* child  = make_process(child_storage, child_map);

    auto pipe = fs::create_pipe();

    ASTIA_CHECK(pipe);

    if (!pipe)
        return;

    mm::shptr<fs::open_file> read  = pipe.value.first;
    mm::shptr<fs::open_file> write = pipe.value.second;

    const auto read_fd  = parent->allocate_descriptor(read, 0);
    const auto write_fd = parent->allocate_descriptor(write, 0);

    ASTIA_CHECK(read_fd && write_fd);

    if (!read_fd || !write_fd)
        return;

    // The parent's descriptor table is the only writer reference pre-fork.
    pipe.value.first  = {};
    pipe.value.second = {};
    write             = {};

    ASTIA_CHECK(child->copy_descriptors_from(*parent));
    ASTIA_CHECK(parent->clear_descriptor(write_fd.value));

    // The child inherited the writer: its reference must keep the reader
    // from reporting a hangup.
    ASTIA_CHECK((read->poll(POLLIN) & POLLHUP) == 0);

    ASTIA_CHECK(child->clear_descriptor(write_fd.value));

    // Last writer gone: the reader now sees the hangup.
    ASTIA_CHECK((read->poll(POLLIN) & POLLHUP) != 0);
}
