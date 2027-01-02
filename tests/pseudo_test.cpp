#include <astia/api/errno.h>
#include <astia/crypto/csprng.hpp>
#include <astia/fs/ready.hpp>
#include <astia/log/klog.hpp>
#include <astia/mm/heap.hpp>

#include "chr/pseudo.hpp"
#include "support/test.hpp"

#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
    astia::u32 ready_calls = 0;
}

namespace astia::fs {
    void notify_ready(file*) {
        ++ready_calls;
    }
} // namespace astia::fs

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

ASTIA_TEST(dev_null_and_zero_semantics) {
    astia::dev::null_device null;
    astia::dev::zero_device zero;

    char       buffer[4] = {'x', 'x', 'x', 'x'};
    const char input[]   = "discard";

    ASTIA_CHECK(null.read(buffer, sizeof buffer, 0) == 0);
    ASTIA_CHECK(null.write(input, sizeof input - 1, 0) == sizeof input - 1);
    ASTIA_CHECK(zero.read(buffer, sizeof buffer, 0) == sizeof buffer);
    ASTIA_CHECK(buffer[0] == 0 && buffer[1] == 0 && buffer[2] == 0 && buffer[3] == 0);
    ASTIA_CHECK(zero.write(input, sizeof input - 1, 0) == sizeof input - 1);
}

ASTIA_TEST(dev_urandom_fills_and_bounds) {
    astia::dev::urandom_device urandom;

    char first[64]  = {};
    char second[64] = {};

    ASTIA_CHECK(urandom.read(first, sizeof first, 0) == sizeof first);
    ASTIA_CHECK(urandom.read(second, sizeof second, 0) == sizeof second);
    ASTIA_CHECK(std::memcmp(first, second, sizeof first) != 0);

    ASTIA_CHECK(urandom.read(nullptr, 0, 0) == 0);
    ASTIA_CHECK(urandom.read(nullptr, 4, 0) == -EFAULT);
    ASTIA_CHECK(urandom.read(first, 1, 0) == 1);
}

ASTIA_TEST(dev_urandom_chunks_large_reads) {
    astia::dev::urandom_device urandom;

    constexpr astia::u32 chunk = astia::crypto::csprng::max_request;

    std::vector<astia::u8> first(static_cast<astia::usz>(chunk) * 2);
    std::vector<astia::u8> second(static_cast<astia::usz>(chunk) * 2);

    ASTIA_CHECK(urandom.read(first.data(), chunk, 0) == static_cast<long>(chunk));
    ASTIA_CHECK(urandom.read(first.data(), chunk + 1, 0) == static_cast<long>(chunk + 1));

    ASTIA_CHECK(urandom.read(first.data(), static_cast<astia::u32>(first.size()), 0) ==
                static_cast<long>(first.size()));
    ASTIA_CHECK(urandom.read(second.data(), static_cast<astia::u32>(second.size()), 0) ==
                static_cast<long>(second.size()));

    ASTIA_CHECK(std::memcmp(first.data(), second.data(), first.size()) != 0);
}

ASTIA_TEST(dev_klog_ring_reads_and_wraps) {
    ASTIA_CHECK(astia::log::klog_read(0, nullptr, 0) == 0);
    ASTIA_CHECK(astia::log::klog_read(0, nullptr, 4) == -EFAULT);

    astia::log::klog_append("hello", 5);
    astia::log::klog_append(" world", 6);

    char text[16]{};

    ASTIA_CHECK(astia::log::klog_read(0, text, sizeof text) == 11);
    ASTIA_CHECK(std::memcmp(text, "hello world", 11) == 0);
    ASTIA_CHECK(astia::log::klog_read(6, text, sizeof text) == 5);
    ASTIA_CHECK(std::memcmp(text, "world", 5) == 0);
    ASTIA_CHECK(astia::log::klog_read(11, text, sizeof text) == 0);
    ASTIA_CHECK(astia::log::klog_read(100, text, sizeof text) == 0);

    const astia::u32  extra = astia::log::klog_capacity + 8;
    std::vector<char> big(extra);

    for (astia::u32 i = 0; i < extra; ++i) {
        big[i] = static_cast<char>('a' + (i % 26));
    }

    astia::log::klog_append(big.data(), extra);

    // 11 earlier bytes + extra = capacity + 19; the oldest retained byte is
    // absolute offset 19, which is big[8].
    char first[16]{};

    ASTIA_CHECK(astia::log::klog_read(0, first, sizeof first) == sizeof first);

    ASTIA_CHECK(astia::log::klog_oldest_offset() == 19);
    ASTIA_CHECK(astia::log::klog_end_offset() == astia::log::klog_capacity + 19);

    for (astia::u32 i = 0; i < sizeof first; ++i) {
        ASTIA_CHECK(first[i] == static_cast<char>('a' + ((8 + i) % 26)));
    }

    ASTIA_CHECK(
        astia::log::klog_read(astia::log::klog_capacity + 19, first, sizeof first) == 0);
    ASTIA_CHECK(astia::log::klog_read(astia::log::klog_capacity + 18, first, 1) == 1);
    ASTIA_CHECK(first[0] == static_cast<char>('a' + ((extra - 1) % 26)));

    astia::dev::klog_device device;

    ASTIA_CHECK(device.read(nullptr, 0, 0) == 0);
    ASTIA_CHECK(device.read(nullptr, 4, 0) == -EFAULT);
    ASTIA_CHECK(device.write("x", 1, 0) == -EINVAL);
}

ASTIA_TEST(dev_klog_file_poll_tracks_unread_bytes) {
    const astia::u64 oldest    = astia::log::klog_oldest_offset();
    const astia::u64 end       = astia::log::klog_end_offset();
    const astia::usz available = static_cast<astia::usz>(end - oldest);

    astia::dev::klog_file opener;
    const astia::u32      before = ready_calls;

    {
        auto handle = opener.open_instance(0);

        ASTIA_CHECK(handle.get() != nullptr);

        auto* file = static_cast<astia::dev::klog_file*>(handle.get());

        ASTIA_CHECK(file->poll(POLLIN, 0) == POLLIN);

        std::vector<char> drain(available);
        astia::fs::buffer entry{drain.data(), drain.size()};

        auto first =
            file->readv(astia::span<const astia::fs::buffer>(&entry, 1), 0, {}, false);

        first.resume();
        ASTIA_CHECK(first.done() && !first.failed());
        ASTIA_CHECK(*first.value() == static_cast<astia::i64>(available));
        ASTIA_CHECK(file->poll(POLLIN, 0) == 0);

        astia::log::klog_append("z", 1);
        ASTIA_CHECK(ready_calls == before + 1);
        ASTIA_CHECK(file->poll(POLLIN, 0) == POLLIN);

        char byte = 0;

        astia::fs::buffer next{&byte, 1};

        auto follow = file->readv(astia::span<const astia::fs::buffer>(&next, 1),
                                  available, {}, true);

        follow.resume();
        ASTIA_CHECK(follow.done() && !follow.failed());
        ASTIA_CHECK(*follow.value() == 1);
        ASTIA_CHECK(byte == 'z');
        ASTIA_CHECK(file->poll(POLLIN, 0) == 0);
    }

    const astia::u32 closed = ready_calls;

    astia::log::klog_append("q", 1);
    ASTIA_CHECK(ready_calls == closed);
}
