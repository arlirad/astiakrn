#include <astia/fs.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../src/fs/filesystems/tmpfs/tmpfs.hpp"
#include "arena.hpp"
#include "test.hpp"

#include <vector>
using astia::operator""_kib;

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace {
    alignas(16) astia::u8 tmpfs_test_heap_storage[256_kib];

    bool no_mapping(astia::u64, astia::u64) {
        return true;
    }

    void initialize_runtime() {
        static bool initialized = false;
        if (initialized)
            return;

        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);
        astia::mm::heap::configure(tmpfs_test_heap_storage,
                                   sizeof tmpfs_test_heap_storage, no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());

        initialized = true;
    }

    bool all_zero(const std::vector<astia::u8>& buffer, astia::usz begin,
                  astia::usz end) {
        for (astia::usz i = begin; i < end; ++i) {
            if (buffer[i] != 0)
                return false;
        }

        return true;
    }
} // namespace

ASTIA_TEST(tmpfs_sparse_write_fills_the_hole_with_zeros) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto file = mount.open_sync("/sparse", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(file));

    const astia::u64 hole   = 3 * astia::mm::phys_region::frame_size + 37;
    const astia::u8  marker = 0x5a;

    ASTIA_CHECK(file->write(&marker, 1, hole) == 1);
    ASTIA_CHECK(file->size() == static_cast<long>(hole + 1));

    std::vector<astia::u8> buffer(hole + 1, 0xff);

    ASTIA_CHECK(file->read(buffer.data(), static_cast<astia::u32>(buffer.size()), 0) ==
                static_cast<long>(buffer.size()));
    ASTIA_CHECK(all_zero(buffer, 0, hole));
    ASTIA_CHECK(buffer[hole] == marker);
}

ASTIA_TEST(tmpfs_truncate_shrink_then_extend_reads_as_zeros) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto file = mount.open_sync("/truncated", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(file));

    const char secret[6] = {'s', 'e', 'c', 'r', 'e', 't'};

    ASTIA_CHECK(file->write(secret, 6, 0) == 6);
    ASTIA_CHECK(file->truncate_sync(0) == 0);

    const char marker = 'X';

    ASTIA_CHECK(file->write(&marker, 1, 5) == 1);
    ASTIA_CHECK(file->size() == 6);

    char buffer[6]{};

    ASTIA_CHECK(file->read(buffer, 6, 0) == 6);
    ASTIA_CHECK(buffer[0] == 0 && buffer[1] == 0 && buffer[2] == 0 && buffer[3] == 0 &&
                buffer[4] == 0);
    ASTIA_CHECK(buffer[5] == marker);

    ASTIA_CHECK(file->truncate_sync(10) == 0);
    ASTIA_CHECK(file->size() == 10);

    char extended[10]{};

    ASTIA_CHECK(file->read(extended, 10, 0) == 10);
    ASTIA_CHECK(extended[5] == marker);
    ASTIA_CHECK(extended[6] == 0 && extended[7] == 0 && extended[8] == 0 &&
                extended[9] == 0);
}

ASTIA_TEST(tmpfs_file_grows_past_its_initial_region) {
    initialize_runtime();

    using astia::fs::filesystems::tmpfs_file;

    auto file = astia::mm::shptr<tmpfs_file>(new tmpfs_file{1});

    ASTIA_CHECK(static_cast<bool>(file));

    auto handle = astia::mm::share<astia::fs::open_file>(file, ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(handle));

    const astia::usz page = astia::mm::phys_region::frame_size;

    std::vector<astia::u8> data(3 * page);

    for (astia::usz i = 0; i < data.size(); ++i) {
        data[i] = static_cast<astia::u8>(i);
    }

    ASTIA_CHECK(handle->write(data.data(), static_cast<astia::u32>(data.size()), 0) ==
                static_cast<long>(data.size()));
    ASTIA_CHECK(file->size() == static_cast<long>(data.size()));

    std::vector<astia::u8> read(data.size(), 0);

    ASTIA_CHECK(handle->read(read.data(), static_cast<astia::u32>(read.size()), 0) ==
                static_cast<long>(read.size()));
    ASTIA_CHECK(read == data);

    ASTIA_CHECK(handle->truncate_sync(4 * page) == 0);
    ASTIA_CHECK(file->size() == static_cast<long>(4 * page));

    std::vector<astia::u8> extended(4 * page, 0xff);

    ASTIA_CHECK(handle->read(extended.data(), static_cast<astia::u32>(extended.size()),
                             0) == static_cast<long>(extended.size()));
    ASTIA_CHECK(extended[3 * page - 1] == data.back());
    ASTIA_CHECK(all_zero(extended, 3 * page, extended.size()));
}

ASTIA_TEST(tmpfs_truncate_then_sparse_write_hides_previous_pages) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto file = mount.open_sync("/reused", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(file));

    const astia::u64 page = astia::mm::phys_region::frame_size;

    std::vector<astia::u8> stale(3 * page, 0xa5);

    ASTIA_CHECK(file->write(stale.data(), static_cast<astia::u32>(stale.size()), 0) ==
                static_cast<long>(stale.size()));
    ASTIA_CHECK(file->truncate_sync(0) == 0);

    const astia::u64 hole   = 2 * page + 100;
    const astia::u8  marker = 0x3c;

    ASTIA_CHECK(file->write(&marker, 1, hole) == 1);
    ASTIA_CHECK(file->size() == static_cast<long>(hole + 1));

    std::vector<astia::u8> buffer(hole + 1, 0xff);

    ASTIA_CHECK(file->read(buffer.data(), static_cast<astia::u32>(buffer.size()), 0) ==
                static_cast<long>(buffer.size()));
    ASTIA_CHECK(all_zero(buffer, 0, hole));
    ASTIA_CHECK(buffer[hole] == marker);

    ASTIA_CHECK(mount.unlink_sync("/reused", false) == 0);

    file = {};

    auto replacement =
        mount.open_sync("/replacement", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(replacement));

    ASTIA_CHECK(replacement->write(&marker, 1, hole) == 1);

    std::vector<astia::u8> reused(hole + 1, 0xff);

    ASTIA_CHECK(replacement->read(reused.data(), static_cast<astia::u32>(reused.size()),
                                  0) == static_cast<long>(reused.size()));
    ASTIA_CHECK(all_zero(reused, 0, hole));
    ASTIA_CHECK(reused[hole] == marker);
}
