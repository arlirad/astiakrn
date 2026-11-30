#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/mm/heap.hpp>

#include "support/test.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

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

namespace {
    using astia::fs::buffer;
    using astia::fs::open_file;
    using astia::fs::open_file_status_flags;
    using astia::io::direction;

    /// A file whose transfers park until the test completes them, so every
    /// interleaving between two operations is explicit.  Synchronous mode
    /// satisfies a transfer inline for the cases that only care about the
    /// position, not the completion order.
    class controlled_node final : public astia::fs::file,
                                  public astia::fs::readable,
                                  public astia::fs::writable {
        public:
        astia::optional<astia::fs::readable&> as_readable() override {
            return *this;
        }

        astia::optional<astia::fs::writable&> as_writable() override {
            return *this;
        }

        astia::core::task<astia::i64> readv(astia::span<const buffer> buffers,
                                            astia::u64 offset, astia::core::cltoken token,
                                            bool nonblock) override {
            return submit_readv(buffers, offset, token, nonblock);
        }

        astia::core::task<astia::i64> writev(astia::span<const buffer> buffers,
                                             astia::u64                offset,
                                             astia::core::cltoken      token,
                                             bool nonblock) override {
            return submit_writev(buffers, offset, token, nonblock);
        }

        long submit(astia::io::request& request) override {
            if (_synchronous) {
                if (request.direction() == direction::output)
                    store(request.offset(), request.buffer(), request.length());

                request.complete(true);

                return static_cast<long>(request.length());
            }

            std::lock_guard<std::mutex> guard(_lock);

            _parked.push_back(parked_entry{&request, request.buffer()});

            return 0;
        }

        long size() const override {
            return static_cast<long>(_size.load(std::memory_order_acquire));
        }

        void set_synchronous(bool value) {
            _synchronous = value;
        }

        astia::usz parked_count() const {
            std::lock_guard<std::mutex> guard(_lock);

            return _parked.size();
        }

        astia::io::request* parked_for(const void* data) const {
            std::lock_guard<std::mutex> guard(_lock);

            for (const auto& entry : _parked) {
                if (entry.data == data)
                    return entry.request;
            }

            return nullptr;
        }

        const astia::u8* storage() const {
            return _storage.data();
        }

        astia::usz storage_size() const {
            return _storage.size();
        }

        bool complete_for(const void* data, astia::i64 moved = -1) {
            astia::io::request* request = parked_for(data);
            if (request == nullptr)
                return false;

            const astia::i64 completion_result =
                moved < 0 ? static_cast<astia::i64>(request->length()) : moved;

            if (request->direction() == direction::output)
                store(request->offset(), request->buffer(), request->length());

            auto* completion = request->completion();
            if (completion == nullptr)
                return false;

            request->acknowledge();

            return completion->complete(completion_result);
        }

        private:
        void store(astia::u64 offset, const void* data, astia::u32 length) {
            std::lock_guard<std::mutex> guard(_lock);

            if (offset + length > _storage.size())
                _storage.resize(static_cast<astia::usz>(offset + length), 0);

            if (length != 0 && data != nullptr)
                std::memcpy(_storage.data() + offset, data, length);

            const astia::u64 end     = offset + length;
            astia::u64       current = _size.load(std::memory_order_acquire);

            while (end > current &&
                   !_size.compare_exchange_weak(current, end, std::memory_order_release,
                                                std::memory_order_acquire)) {
            }
        }

        struct parked_entry {
            astia::io::request* request;
            const void*         data;
        };

        mutable std::mutex        _lock;
        std::vector<parked_entry> _parked;
        std::vector<astia::u8>    _storage;
        std::atomic<astia::u64>   _size{0};
        bool                      _synchronous = false;
    };

    astia::mm::shptr<astia::fs::file> parent_of(controlled_node& node) {
        return astia::mm::shptr<astia::fs::file>::borrowed(&node);
    }

    template <typename T>
    void run_in_thread(astia::core::task<T>& task) {
        std::thread worker([&] { task.resume(); });

        worker.join();
    }

    /// The request queue inside `file` is owned by the submission context; it
    /// is not a general-purpose concurrent API.  Let the two test threads
    /// overlap operations while only one of them enters the engine at a time:
    /// the first task parks before the second ever touches the queue, so both
    /// transfers are in flight without two threads driving the queue.
    template <typename T>
    void resume_serialized(std::mutex& engine, astia::core::task<T>& task) {
        std::lock_guard<std::mutex> guard(engine);

        task.resume();
    }

    template <typename A, typename B>
    void run_pair_in_threads(astia::core::task<A>& first, astia::core::task<B>& second) {
        std::mutex engine;

        std::thread first_thread([&] { resume_serialized(engine, first); });
        std::thread second_thread([&] { resume_serialized(engine, second); });

        first_thread.join();
        second_thread.join();
    }

    astia::u8 pattern(astia::u64 offset, astia::usz index) {
        return static_cast<astia::u8>(offset + index);
    }
} // namespace

ASTIA_TEST(fs_shared_description_reads_reserve_disjoint_ranges) {
    controlled_node node;
    open_file       file(parent_of(node), open_file_status_flags::none);

    astia::u8 first[8]{};
    astia::u8 second[8]{};

    auto first_task  = file.read(astia::span<astia::u8>(first, sizeof first));
    auto second_task = file.read(astia::span<astia::u8>(second, sizeof second));

    run_pair_in_threads(first_task, second_task);

    ASTIA_CHECK(!first_task.done());
    ASTIA_CHECK(!second_task.done());
    ASTIA_CHECK(node.parked_count() == 2);

    if (node.parked_count() != 2)
        return;

    astia::io::request* first_request  = node.parked_for(first);
    astia::io::request* second_request = node.parked_for(second);

    ASTIA_CHECK(first_request != nullptr);
    ASTIA_CHECK(second_request != nullptr);

    if (first_request == nullptr || second_request == nullptr)
        return;

    const astia::u64 first_offset  = first_request->offset();
    const astia::u64 second_offset = second_request->offset();

    ASTIA_CHECK(first_offset != second_offset);
    ASTIA_CHECK((first_offset == 0 && second_offset == 8) ||
                (first_offset == 8 && second_offset == 0));

    for (astia::usz i = 0; i < sizeof first; ++i) {
        first[i]  = pattern(first_offset, i);
        second[i] = pattern(second_offset, i);
    }

    // Complete the higher range first: a completion must not move the range
    // another in-flight read already reserved.
    if (first_offset > second_offset) {
        ASTIA_CHECK(node.complete_for(first));
        ASTIA_CHECK(node.complete_for(second));
    }
    else {
        ASTIA_CHECK(node.complete_for(second));
        ASTIA_CHECK(node.complete_for(first));
    }

    ASTIA_CHECK(first_task.done());
    ASTIA_CHECK(second_task.done());
    ASTIA_CHECK(!first_task.failed());
    ASTIA_CHECK(!second_task.failed());
    ASTIA_CHECK(first_task.value() != nullptr && *first_task.value() == 8);
    ASTIA_CHECK(second_task.value() != nullptr && *second_task.value() == 8);

    for (astia::usz i = 0; i < sizeof first; ++i) {
        ASTIA_CHECK(first[i] == pattern(first_offset, i));
        ASTIA_CHECK(second[i] == pattern(second_offset, i));
    }

    astia::u8 third[1]{};
    auto      third_task = file.read(astia::span<astia::u8>(third, sizeof third));

    run_in_thread(third_task);

    ASTIA_CHECK(node.parked_count() == 3);

    astia::io::request* third_request = node.parked_for(third);

    ASTIA_CHECK(third_request != nullptr);

    if (third_request != nullptr)
        ASTIA_CHECK(third_request->offset() == 16);

    ASTIA_CHECK(node.complete_for(third));
    ASTIA_CHECK(third_task.done());
    ASTIA_CHECK(third_task.value() != nullptr && *third_task.value() == 1);
}

ASTIA_TEST(fs_shared_description_appends_reserve_disjoint_ranges) {
    controlled_node node;
    open_file       file(parent_of(node), open_file_status_flags::append);

    const astia::u8 first[4]{1, 2, 3, 4};
    const astia::u8 second[4]{5, 6, 7, 8};

    auto first_task  = file.write(astia::span<const astia::u8>(first, sizeof first));
    auto second_task = file.write(astia::span<const astia::u8>(second, sizeof second));

    run_pair_in_threads(first_task, second_task);

    ASTIA_CHECK(!first_task.done());
    ASTIA_CHECK(!second_task.done());
    ASTIA_CHECK(node.parked_count() == 2);

    if (node.parked_count() != 2)
        return;

    astia::io::request* first_request  = node.parked_for(first);
    astia::io::request* second_request = node.parked_for(second);

    ASTIA_CHECK(first_request != nullptr);
    ASTIA_CHECK(second_request != nullptr);

    if (first_request == nullptr || second_request == nullptr)
        return;

    const astia::u64 first_offset  = first_request->offset();
    const astia::u64 second_offset = second_request->offset();

    ASTIA_CHECK(first_offset != second_offset);
    ASTIA_CHECK((first_offset == 0 && second_offset == 4) ||
                (first_offset == 4 && second_offset == 0));

    if (first_offset > second_offset) {
        ASTIA_CHECK(node.complete_for(first));
        ASTIA_CHECK(node.complete_for(second));
    }
    else {
        ASTIA_CHECK(node.complete_for(second));
        ASTIA_CHECK(node.complete_for(first));
    }

    ASTIA_CHECK(first_task.done());
    ASTIA_CHECK(second_task.done());
    ASTIA_CHECK(!first_task.failed());
    ASTIA_CHECK(!second_task.failed());
    ASTIA_CHECK(first_task.value() != nullptr && *first_task.value() == 4);
    ASTIA_CHECK(second_task.value() != nullptr && *second_task.value() == 4);

    const astia::u8* stored = node.storage();

    ASTIA_CHECK(node.storage_size() == 8);
    ASTIA_CHECK(node.size() == 8);

    if (node.storage_size() == 8) {
        for (astia::usz i = 0; i < sizeof first; ++i) {
            ASTIA_CHECK(stored[first_offset + i] == first[i]);
            ASTIA_CHECK(stored[second_offset + i] == second[i]);
        }
    }
}

ASTIA_TEST(fs_independent_descriptions_advance_independently) {
    controlled_node node;
    open_file       first(parent_of(node), open_file_status_flags::none);
    open_file       second(parent_of(node), open_file_status_flags::none);

    astia::u8 first_buffer[4]{};
    astia::u8 second_buffer[4]{};

    auto first_task =
        first.read(astia::span<astia::u8>(first_buffer, sizeof first_buffer));
    auto second_task =
        second.read(astia::span<astia::u8>(second_buffer, sizeof second_buffer));

    run_pair_in_threads(first_task, second_task);

    ASTIA_CHECK(node.parked_count() == 2);

    if (node.parked_count() != 2)
        return;

    astia::io::request* first_request  = node.parked_for(first_buffer);
    astia::io::request* second_request = node.parked_for(second_buffer);

    ASTIA_CHECK(first_request != nullptr);
    ASTIA_CHECK(second_request != nullptr);

    if (first_request == nullptr || second_request == nullptr)
        return;

    ASTIA_CHECK(first_request->offset() == 0);
    ASTIA_CHECK(second_request->offset() == 0);

    ASTIA_CHECK(node.complete_for(first_buffer));
    ASTIA_CHECK(node.complete_for(second_buffer));

    ASTIA_CHECK(first_task.done());
    ASTIA_CHECK(second_task.done());
    ASTIA_CHECK(first_task.value() != nullptr && *first_task.value() == 4);
    ASTIA_CHECK(second_task.value() != nullptr && *second_task.value() == 4);
}

ASTIA_TEST(fs_positioned_read_does_not_touch_the_shared_position) {
    controlled_node node;
    open_file       file(parent_of(node), open_file_status_flags::none);

    ASTIA_CHECK(file.seek(4, 0) == 4);

    astia::u8 sequential[4]{};
    astia::u8 positioned[4]{};

    auto sequential_task =
        file.read(astia::span<astia::u8>(sequential, sizeof sequential));
    auto positioned_task =
        file.read(astia::span<astia::u8>(positioned, sizeof positioned), 100);

    run_pair_in_threads(sequential_task, positioned_task);

    ASTIA_CHECK(node.parked_count() == 2);

    if (node.parked_count() != 2)
        return;

    astia::io::request* sequential_request = node.parked_for(sequential);
    astia::io::request* positioned_request = node.parked_for(positioned);

    ASTIA_CHECK(sequential_request != nullptr);
    ASTIA_CHECK(positioned_request != nullptr);

    if (sequential_request == nullptr || positioned_request == nullptr)
        return;

    ASTIA_CHECK(sequential_request->offset() == 4);
    ASTIA_CHECK(positioned_request->offset() == 100);

    for (astia::usz i = 0; i < sizeof positioned; ++i) {
        sequential[i] = pattern(4, i);
        positioned[i] = pattern(100, i);
    }

    // The explicit-offset read completes first and must leave the sequential
    // reservation alone.
    ASTIA_CHECK(node.complete_for(positioned));
    ASTIA_CHECK(node.complete_for(sequential));

    ASTIA_CHECK(sequential_task.done());
    ASTIA_CHECK(positioned_task.done());
    ASTIA_CHECK(sequential_task.value() != nullptr && *sequential_task.value() == 4);
    ASTIA_CHECK(positioned_task.value() != nullptr && *positioned_task.value() == 4);

    astia::u8 next[1]{};
    auto      next_task = file.read(astia::span<astia::u8>(next, sizeof next));

    run_in_thread(next_task);

    astia::io::request* next_request = node.parked_for(next);

    ASTIA_CHECK(next_request != nullptr);

    if (next_request != nullptr)
        ASTIA_CHECK(next_request->offset() == 8);

    ASTIA_CHECK(node.complete_for(next));
}

ASTIA_TEST(fs_positioned_sync_io_does_not_touch_the_shared_position) {
    controlled_node node;

    node.set_synchronous(true);

    open_file file(parent_of(node), open_file_status_flags::none);

    ASTIA_CHECK(file.seek(5, 0) == 5);

    astia::u8 data[4]{};

    auto explicit_read = file.read(astia::span<astia::u8>(data, sizeof data), 100);

    ASTIA_CHECK(explicit_read.resume());
    ASTIA_CHECK(explicit_read.done());
    ASTIA_CHECK(!explicit_read.failed());
    ASTIA_CHECK(explicit_read.value() != nullptr && *explicit_read.value() == 4);
    ASTIA_CHECK(file.seek(0, 1) == 5);

    ASTIA_CHECK(file.read(data, static_cast<astia::u32>(sizeof data), 100) == 4);
    ASTIA_CHECK(file.seek(0, 1) == 5);

    ASTIA_CHECK(file.write(data, static_cast<astia::u32>(sizeof data), 100) == 4);
    ASTIA_CHECK(file.seek(0, 1) == 5);

    auto current = file.read(astia::span<astia::u8>(data, sizeof data));

    ASTIA_CHECK(current.resume());
    ASTIA_CHECK(current.done());
    ASTIA_CHECK(!current.failed());
    ASTIA_CHECK(current.value() != nullptr && *current.value() == 4);
    ASTIA_CHECK(file.seek(0, 1) == 9);
}

ASTIA_TEST(fs_short_read_returns_the_unused_tail) {
    controlled_node node;
    open_file       file(parent_of(node), open_file_status_flags::none);

    astia::u8 buffer[8]{};
    auto      task = file.read(astia::span<astia::u8>(buffer, sizeof buffer));

    run_in_thread(task);

    ASTIA_CHECK(node.parked_count() == 1);
    ASTIA_CHECK(node.complete_for(buffer, 3));
    ASTIA_CHECK(task.done());
    ASTIA_CHECK(task.value() != nullptr && *task.value() == 3);

    astia::u8 next[1]{};
    auto      next_task = file.read(astia::span<astia::u8>(next, sizeof next));

    run_in_thread(next_task);

    astia::io::request* next_request = node.parked_for(next);

    ASTIA_CHECK(next_request != nullptr);

    if (next_request != nullptr)
        ASTIA_CHECK(next_request->offset() == 3);

    ASTIA_CHECK(node.complete_for(next, 0));
    ASTIA_CHECK(next_task.done());
    ASTIA_CHECK(next_task.value() != nullptr && *next_task.value() == 0);

    astia::u8 again[1]{};
    auto      again_task = file.read(astia::span<astia::u8>(again, sizeof again));

    run_in_thread(again_task);

    astia::io::request* again_request = node.parked_for(again);

    ASTIA_CHECK(again_request != nullptr);

    if (again_request != nullptr)
        ASTIA_CHECK(again_request->offset() == 3);

    ASTIA_CHECK(node.complete_for(again, 1));
}
