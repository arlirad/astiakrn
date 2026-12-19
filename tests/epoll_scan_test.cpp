#include <astia/core/resume_queue.hpp>
#include <astia/fs.hpp>
#include <astia/mm/heap.hpp>

#include "../src/fs/epoll_watch_table.hpp"
#include "../src/ipc/pipe.hpp"
#include "support/test.hpp"

#include <cstdlib>

namespace astia::mm::heap {
    optional<u8*> alloc(usz bytes) {
        if (bytes == 0)
            return error_t::einval;

        void* memory = std::malloc(bytes);
        if (memory == nullptr)
            return error_t::enomem;

        return static_cast<u8*>(memory);
    }

    void free(void* pointer) {
        std::free(pointer);
    }
} // namespace astia::mm::heap

namespace astia::fs {
    open_file::~open_file() {
        if (_parent)
            _parent->close(_flags);
    }

    long open_file::reserve_append(u32, u64* offset) {
        if (offset == nullptr)
            return -EINVAL;

        *offset = 0;

        return 0;
    }

    void open_file::commit_append(u64, long) {}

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
    using astia::fs::open_file;
    using astia::mm::shptr;

    struct endpoints {
        shptr<open_file> read;
        shptr<open_file> write;
    };

    astia::optional<endpoints> make_pipe() {
        auto created = astia::fs::create_pipe();
        if (!created)
            return created.error;

        endpoints result{created.value.first, created.value.second};

        return result;
    }

    template <typename T>
    astia::i64 run_now(astia::core::task<T>& task) {
        task.resume();

        if (!task.done() || task.failed())
            return -1;

        return static_cast<astia::i64>(*task.value());
    }

    astia::i64 fill(open_file& writer, astia::u8* buffer, astia::usz length) {
        auto task = writer.write(astia::span<const astia::u8>(buffer, length));

        return run_now(task);
    }

    astia::i64 drain(open_file& reader, astia::u8* buffer, astia::usz length) {
        auto task = reader.read(astia::span<astia::u8>(buffer, length));

        return run_now(task);
    }
} // namespace

ASTIA_TEST(epoll_scan_attributes_readiness_to_the_ready_watch) {
    auto first  = make_pipe();
    auto second = make_pipe();

    ASTIA_CHECK(first && second);

    if (!first || !second)
        return;

    astia::fs::epoll_watch_table watches;

    // Two read ends in one table; the second pipe is watched second.
    ASTIA_CHECK(watches.add(3, first.value.read, POLLIN, 0x11) == 0);
    ASTIA_CHECK(watches.add(4, second.value.read, POLLIN, 0x22) == 0);
    ASTIA_CHECK(watches.add(4, second.value.read, POLLIN, 0x22) == -EEXIST);

    astia_epoll_event events[2]{};

    // Both pipes empty: nothing is delivered.
    ASTIA_CHECK(watches.scan(events, 2) == 0);

    astia::u8 byte = 0x5a;

    ASTIA_CHECK(fill(*second.value.write, &byte, 1) == 1);

    // Exactly one event, for the second watch, carrying its own data - not
    // the first watch's.
    ASTIA_CHECK(watches.scan(events, 2) == 1);
    ASTIA_CHECK(events[0].events == POLLIN);
    ASTIA_CHECK(events[0].data == 0x22);

    astia::u8 drained = 0;

    ASTIA_CHECK(drain(*second.value.read, &drained, 1) == 1);
    ASTIA_CHECK(drained == byte);
    ASTIA_CHECK(watches.scan(events, 2) == 0);
}

ASTIA_TEST(epoll_scan_is_position_independent) {
    auto first  = make_pipe();
    auto second = make_pipe();

    ASTIA_CHECK(first && second);

    if (!first || !second)
        return;

    astia::fs::epoll_watch_table watches;

    // The ready pipe is watched first this time: attribution must still
    // follow the watch, not the position.
    ASTIA_CHECK(watches.add(3, second.value.read, POLLIN, 0x22) == 0);
    ASTIA_CHECK(watches.add(4, first.value.read, POLLIN, 0x11) == 0);

    astia::u8 byte = 0x5a;

    ASTIA_CHECK(fill(*second.value.write, &byte, 1) == 1);

    astia_epoll_event events[2]{};

    ASTIA_CHECK(watches.scan(events, 2) == 1);
    ASTIA_CHECK(events[0].events == POLLIN);
    ASTIA_CHECK(events[0].data == 0x22);
}
