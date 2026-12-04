#include <astia/api/aio.h>

#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/share.hpp>

#include "arena.hpp"
#include "test.hpp"

using astia::operator""_kib;

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace {
    alignas(16) astia::u8 shm_test_heap_storage[256_kib];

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
        astia::mm::heap::configure(shm_test_heap_storage, sizeof shm_test_heap_storage,
                                   no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());

        initialized = true;
    }

    long open_shared(const char* name, astia::u32 flags, astia::u16 permissions,
                     astia::uid_t euid, astia::gid_t egid, bool privileged,
                     astia::mm::shptr<astia::fs::open_file>* result = nullptr) {
        astia::mm::shptr<astia::fs::open_file> handle;

        const long rc = astia::fs::open_shared_memory(
            name, flags,
            astia::fs::file_mode(astia::fs::file_type::regular,
                                 astia::fs::file_permissions{permissions}),
            euid, egid, privileged, handle);

        if (result != nullptr)
            *result = handle;

        return rc;
    }

    astia::uid_t user_a{1000};
    astia::uid_t user_b{1001};
    astia::gid_t group_a{1000};
    astia::gid_t group_b{1001};
} // namespace

ASTIA_TEST(shm_owner_can_unlink) {
    initialize_runtime();

    ASTIA_CHECK(open_shared("/owner-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0600,
                            user_a, group_a, false) == 0);

    ASTIA_CHECK(astia::fs::unlink_shared_memory("/owner-object", user_a, false) == 0);
    ASTIA_CHECK(open_shared("/owner-object", ASTIA_AIO_O_RDONLY, 0600, user_a, group_a,
                            false) == -ENOENT);
}

ASTIA_TEST(shm_non_owner_unlink_is_denied) {
    initialize_runtime();

    ASTIA_CHECK(open_shared("/guarded-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0666,
                            user_a, group_a, false) == 0);
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/guarded-object", user_b, false) ==
                -EACCES);
    ASTIA_CHECK(open_shared("/guarded-object", ASTIA_AIO_O_RDONLY, 0666, user_b, group_b,
                            false) == 0);
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/guarded-object", user_a, false) == 0);
}

ASTIA_TEST(shm_root_can_unlink_another_users_object) {
    initialize_runtime();

    ASTIA_CHECK(open_shared("/root-unlink", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0600,
                            user_a, group_a, false) == 0);
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/root-unlink", astia::uid_t{0}, true) ==
                0);
    ASTIA_CHECK(open_shared("/root-unlink", ASTIA_AIO_O_RDONLY, 0600, user_a, group_a,
                            false) == -ENOENT);
}

ASTIA_TEST(shm_open_honours_object_permission_bits) {
    initialize_runtime();

    ASTIA_CHECK(open_shared("/private-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0600,
                            user_a, group_a, false) == 0);
    ASTIA_CHECK(open_shared("/private-object", ASTIA_AIO_O_RDONLY, 0600, user_b, group_b,
                            false) == -EACCES);
    ASTIA_CHECK(open_shared("/private-object", ASTIA_AIO_O_RDWR, 0600, user_b, group_b,
                            false) == -EACCES);
    ASTIA_CHECK(open_shared("/private-object", ASTIA_AIO_O_RDWR, 0600, user_a, group_a,
                            false) == 0);
    ASTIA_CHECK(open_shared("/private-object", ASTIA_AIO_O_RDONLY, 0600, astia::uid_t{0},
                            group_a, true) == 0);

    ASTIA_CHECK(open_shared("/public-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0666,
                            user_a, group_a, false) == 0);
    ASTIA_CHECK(open_shared("/public-object", ASTIA_AIO_O_RDWR, 0666, user_b, group_b,
                            false) == 0);

    ASTIA_CHECK(open_shared("/readable-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR,
                            0644, user_a, group_a, false) == 0);
    ASTIA_CHECK(open_shared("/readable-object", ASTIA_AIO_O_RDONLY, 0644, user_b, group_b,
                            false) == 0);
    ASTIA_CHECK(open_shared("/readable-object", ASTIA_AIO_O_WRONLY, 0644, user_b, group_b,
                            false) == -EACCES);
    ASTIA_CHECK(open_shared("/readable-object", ASTIA_AIO_O_RDWR, 0644, user_b, group_b,
                            false) == -EACCES);

    ASTIA_CHECK(astia::fs::unlink_shared_memory("/private-object", user_a, false) == 0);
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/public-object", user_a, false) == 0);
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/readable-object", user_a, false) == 0);
}

ASTIA_TEST(shm_created_object_owned_by_effective_credentials) {
    initialize_runtime();

    astia::mm::shptr<astia::fs::open_file> handle;

    ASTIA_CHECK(open_shared("/effective-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR,
                            0640, user_b, group_b, false, &handle) == 0);
    ASTIA_CHECK(handle);
    ASTIA_CHECK(handle->parent()->uid() == user_b);
    ASTIA_CHECK(handle->parent()->gid() == group_b);
    ASTIA_CHECK(handle->parent()->mode().permissions().raw() == 0640);

    ASTIA_CHECK(open_shared("/effective-object", ASTIA_AIO_O_RDONLY, 0, user_b, group_b,
                            false) == 0);
    ASTIA_CHECK(open_shared("/effective-object", ASTIA_AIO_O_RDONLY, 0, user_a, group_b,
                            false) == 0);
    ASTIA_CHECK(open_shared("/effective-object", ASTIA_AIO_O_RDONLY, 0, user_a, group_a,
                            false) == -EACCES);

    ASTIA_CHECK(astia::fs::unlink_shared_memory("/effective-object", user_b, false) == 0);
}

ASTIA_TEST(shm_unlink_keeps_existing_open_description_alive) {
    initialize_runtime();

    astia::mm::shptr<astia::fs::open_file> handle;

    ASTIA_CHECK(open_shared("/live-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0600,
                            user_a, group_a, false, &handle) == 0);
    ASTIA_CHECK(handle);

    const astia::u8 before = 0x11;
    const astia::u8 after  = 0x22;

    ASTIA_CHECK(handle->write(&before, 1, 0) == 1);
    ASTIA_CHECK(handle->parent()->nlink() == 1);
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/live-object", user_a, false) == 0);
    ASTIA_CHECK(handle->parent()->nlink() == 0);
    ASTIA_CHECK(handle->write(&after, 1, 0) == 1);

    astia::u8 byte = 0;

    ASTIA_CHECK(handle->read(&byte, 1, 0) == 1);
    ASTIA_CHECK(byte == after);
    ASTIA_CHECK(open_shared("/live-object", ASTIA_AIO_O_RDONLY, 0600, user_a, group_a,
                            false) == -ENOENT);

    astia::mm::shptr<astia::fs::open_file> recreated;

    ASTIA_CHECK(open_shared("/live-object", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR, 0600,
                            user_b, group_b, false, &recreated) == 0);
    ASTIA_CHECK(recreated);
    ASTIA_CHECK(recreated->parent()->nlink() == 1);
    ASTIA_CHECK(handle->parent().get() != recreated->parent().get());
    ASTIA_CHECK(astia::fs::unlink_shared_memory("/live-object", user_b, false) == 0);
}
