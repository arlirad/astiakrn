#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/blk/cache.hpp>

#include "test.hpp"

#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

namespace {
    long read_storage(void* context, void* buffer, astia::u32 length, astia::u64 offset) {
        const auto& storage = *static_cast<const std::vector<astia::u8>*>(context);

        if (offset > storage.size() || length > storage.size() - offset)
            return -EINVAL;

        if (length == 0)
            return 0;

        std::memcpy(buffer, storage.data() + offset, length);

        return length;
    }

    class synthetic_blkdev final : public astia::dev::blk::blkdev {
        public:
        synthetic_blkdev()
            : blkdev("synthetic", 6, 2), storage_{'a', 's', 't', 'i', 'a', '!'} {}

        std::vector<astia::u8> storage_;

        private:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            return read_storage(&storage_, buffer, length, offset);
        }
    };

    class writable_blkdev final : public astia::dev::blk::blkdev {
        public:
        writable_blkdev() : blkdev("writable", 128, 2), storage_(128, 0) {}

        std::vector<astia::u8> storage_;
        std::atomic<unsigned>  read_calls_{0};
        std::atomic<unsigned>  write_calls_{0};

        private:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            ++read_calls_;

            return read_storage(&storage_, buffer, length, offset);
        }

        long write_blocks(const void* buffer, astia::u32 length,
                          astia::u64 offset) override {
            ++write_calls_;

            if (offset > storage_.size() || length > storage_.size() - offset)
                return -EINVAL;

            if (length == 0)
                return 0;

            std::memcpy(storage_.data() + offset, buffer, length);

            return length;
        }
    };

    /// Fails every block read after the first, so a multi-block transfer stops
    /// with partial progress.
    class failing_blkdev final : public astia::dev::blk::blkdev {
        public:
        failing_blkdev() : blkdev("failing", 8, 2), storage_(8, 'f') {}

        std::vector<astia::u8> storage_;
        astia::u32             reads_ = 0;

        private:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            if (++reads_ > 1)
                return -EIO;

            return read_storage(&storage_, buffer, length, offset);
        }
    };
} // namespace

ASTIA_TEST(blkdev_reads_at_offset) {
    synthetic_blkdev device;

    char buffer[4]{};

    ASTIA_CHECK(device.read(buffer, sizeof buffer, 2) == sizeof buffer);
    ASTIA_CHECK(std::memcmp(buffer, "tia!", sizeof buffer) == 0);
}

ASTIA_TEST(blkdev_rejects_invalid_read) {
    synthetic_blkdev device;

    ASTIA_CHECK(device.read(nullptr, 0, 6) == 0);
    ASTIA_CHECK(device.read(nullptr, 0, 8) == -EINVAL);
    ASTIA_CHECK(device.read(nullptr, 2, 4) == -EINVAL);
    ASTIA_CHECK(device.read(nullptr, 2, 6) == -EINVAL);
}

ASTIA_TEST(blkdev_submit_serves_unaligned_request_from_cache) {
    synthetic_blkdev device;

    char buffer[2]{};

    astia::core::clsource request_source;
    astia::io::request    request(request_source, buffer, sizeof buffer, 1, 0,
                                  astia::io::direction::input);

    ASTIA_CHECK(device.submit(request) == 2);
    ASTIA_CHECK(std::memcmp(buffer, "st", sizeof buffer) == 0);

    request.offset(2);
    ASTIA_CHECK(device.submit(request) == 2);
    ASTIA_CHECK(std::memcmp(buffer, "ti", sizeof buffer) == 0);
}

ASTIA_TEST(blkdev_submit_reports_partial_transfer_error) {
    failing_blkdev device;

    char buffer[6]{};

    astia::core::clsource request_source;
    astia::io::request    request(request_source, buffer, sizeof buffer, 1, 0,
                                  astia::io::direction::input);

    // The first block loads, the second fails: the request must surface the
    // error, not a short positive count that reads as "satisfied, done".
    ASTIA_CHECK(device.submit(request) == -EIO);
}

ASTIA_TEST(blkdev_submit_bounds_eviction_retries) {
    writable_blkdev device;

    char buffer[4]{};

    astia::core::clsource request_source;
    astia::io::request    request(request_source, buffer, sizeof buffer, 1, 0,
                                  astia::io::direction::input);

    // Every copy attempt observes an evicted entry: the retry loop must give
    // up with -EAGAIN instead of spinning forever.
    astia::dev::blk::force_cache_evictions(1000);

    ASTIA_CHECK(device.submit(request) == -EAGAIN);

    // A few forced retries still succeed once the entry stays put.
    astia::dev::blk::force_cache_evictions(2);

    ASTIA_CHECK(device.submit(request) == static_cast<long>(sizeof buffer));

    astia::dev::blk::force_cache_evictions(0);
}

ASTIA_TEST(blkdev_write_is_read_only) {
    synthetic_blkdev device;

    const char buffer[2] = {'x', 'y'};

    ASTIA_CHECK(device.write(buffer, sizeof buffer, 0) == -EROFS);
}

ASTIA_TEST(blkdev_partial_write_merges_into_the_block) {
    writable_blkdev device;

    const char buffer[3] = {'x', 'y', 'z'};

    ASTIA_CHECK(device.write(buffer, sizeof buffer, 1) == 3);
    // One write for the merged partial block, one for the fully covered block.
    ASTIA_CHECK(device.write_calls_ == 2);

    const astia::u8 expected[4] = {0, 'x', 'y', 'z'};

    ASTIA_CHECK(std::memcmp(device.storage_.data(), expected, sizeof expected) == 0);

    device.flush();

    ASTIA_CHECK(device.write_calls_ == 2);
}

ASTIA_TEST(blkdev_partial_read_sees_merged_write) {
    writable_blkdev device;

    const char value = 'q';

    ASTIA_CHECK(device.write(&value, 1, 1) == 1);

    char out = 0;

    ASTIA_CHECK(device.read(&out, 1, 1) == 1);
    ASTIA_CHECK(out == 'q');
}

ASTIA_TEST(blkdev_aligned_write_flushes_overlapping_blocks_first) {
    writable_blkdev device;

    const char partial = 'm';

    ASTIA_CHECK(device.write(&partial, 1, 1) == 1);

    const char aligned[2] = {'a', 'b'};

    ASTIA_CHECK(device.write(aligned, sizeof aligned, 0) == 2);
    // One write for the flushed dirty block, one for the aligned transfer.
    ASTIA_CHECK(device.write_calls_ == 2);

    const astia::u8 expected[2] = {'a', 'b'};

    ASTIA_CHECK(std::memcmp(device.storage_.data(), expected, sizeof expected) == 0);
}

ASTIA_TEST(blkdev_cache_evicts_and_flushes_dirty_blocks) {
    writable_blkdev device;

    for (unsigned i = 0; i < 40; ++i) {
        const char value = static_cast<char>(i + 1);

        ASTIA_CHECK(device.write(&value, 1, i * 2 + 1) == 1);
    }

    device.flush();

    for (unsigned i = 0; i < 40; ++i) {
        ASTIA_CHECK(device.storage_[i * 2 + 1] == static_cast<astia::u8>(i + 1));
    }
}

ASTIA_TEST(blkdev_flush_is_idempotent) {
    writable_blkdev device;

    const char value = 'k';

    ASTIA_CHECK(device.write(&value, 1, 3) == 1);

    device.flush();

    const unsigned writes = device.write_calls_;

    device.flush();

    ASTIA_CHECK(device.write_calls_ == writes);
}

ASTIA_TEST(blkdev_submit_writes_partial_request_through_the_cache) {
    writable_blkdev device;

    char buffer[3] = {'p', 'q', 'r'};

    astia::core::clsource request_source;
    astia::io::request    request(request_source, buffer, sizeof buffer, 3, 0,
                                  astia::io::direction::output);

    ASTIA_CHECK(device.submit(request) == 3);

    device.flush();

    ASTIA_CHECK(device.storage_[3] == 'p');
    ASTIA_CHECK(device.storage_[4] == 'q');
    ASTIA_CHECK(device.storage_[5] == 'r');
}

ASTIA_TEST(blkdev_concurrent_partial_writes_on_one_block) {
    writable_blkdev device;

    std::atomic<bool> failed{false};

    auto writer = [&device, &failed](unsigned offset, char value) {
        for (unsigned i = 0; i < 2000; ++i) {
            if (device.write(&value, 1, offset) != 1)
                failed = true;
        }
    };

    std::thread first(writer, 0, 'a');
    std::thread second(writer, 1, 'b');

    first.join();
    second.join();

    ASTIA_CHECK(!failed.load());

    device.flush();

    ASTIA_CHECK(device.storage_[0] == 'a');
    ASTIA_CHECK(device.storage_[1] == 'b');
}

ASTIA_TEST(blkdev_concurrent_writes_across_cache_capacity) {
    writable_blkdev device;

    constexpr unsigned workers_count = 8;
    constexpr unsigned blocks        = 64;

    std::atomic<bool>        failed{false};
    std::vector<std::thread> workers;

    for (unsigned worker = 0; worker < workers_count; ++worker) {
        workers.emplace_back([&device, &failed, worker] {
            for (unsigned block = worker; block < blocks; block += workers_count) {
                const char value = static_cast<char>(block + 1);

                if (device.write(&value, 1, block * 2) != 1)
                    failed = true;
            }
        });
    }

    for (std::thread& worker : workers) {
        worker.join();
    }

    ASTIA_CHECK(!failed.load());

    device.flush();

    for (unsigned block = 0; block < blocks; ++block) {
        ASTIA_CHECK(device.storage_[block * 2] == static_cast<astia::u8>(block + 1));
    }
}

ASTIA_TEST(blkdev_refuses_unaligned_io_in_interrupt_context) {
    writable_blkdev device;

    char buffer[1] = {'a'};

    astia::arch::cpu::interrupt_enter();

    const long refused_write = device.write(buffer, sizeof buffer, 1);
    const long refused_read  = device.read(buffer, sizeof buffer, 1);

    astia::arch::cpu::interrupt_exit();

    ASTIA_CHECK(refused_write == -EAGAIN);
    ASTIA_CHECK(refused_read == -EAGAIN);

    // Interrupt context never started the merge: the same request is served
    // once the interrupt returns.
    ASTIA_CHECK(device.write(buffer, sizeof buffer, 1) == 1);
    ASTIA_CHECK(device.read(buffer, sizeof buffer, 1) == 1);
    ASTIA_CHECK(device.storage_[1] == 'a');
}
