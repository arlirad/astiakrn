#include "arena.hpp"
#include "test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include <astia/fs.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>

#include "../src/fs/filesystems/tmpfs/tmpfs.hpp"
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

    astia::fs::creation_attributes
    directory_attributes(astia::u16 permissions = 0777, astia::uid_t uid = astia::uid_t{},
                         astia::gid_t gid = astia::gid_t{}) {
        return astia::fs::creation_attributes{astia::fs::file_permissions{permissions},
                                              uid, gid};
    }

    astia::fs::creation_attributes symlink_attributes(astia::uid_t uid = astia::uid_t{},
                                                      astia::gid_t gid = astia::gid_t{}) {
        return astia::fs::creation_attributes{astia::fs::default_symlink_permissions, uid,
                                              gid};
    }
} // namespace

ASTIA_TEST(tmpfs_ownership_follows_inode_across_hard_links) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto file = mount.open_sync("/owned", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(file));

    ASTIA_CHECK(mount.chown_sync("/owned", astia::uid_t{1000}, astia::gid_t{1000}) == 0);
    ASTIA_CHECK(mount.node_uid("/owned") == astia::uid_t{1000});
    ASTIA_CHECK(mount.node_gid("/owned") == astia::gid_t{1000});

    ASTIA_CHECK(mount.link_sync("/owned", "/alias") == 0);
    ASTIA_CHECK(mount.node_inode("/alias") == mount.node_inode("/owned"));
    ASTIA_CHECK(mount.node_uid("/alias") == astia::uid_t{1000});

    ASTIA_CHECK(mount.chown_sync("/alias", astia::uid_t{2000}, astia::gid_t{2000}) == 0);
    ASTIA_CHECK(mount.node_uid("/owned") == astia::uid_t{2000});
    ASTIA_CHECK(mount.node_gid("/owned") == astia::gid_t{2000});
    ASTIA_CHECK(mount.node_uid("/alias") == astia::uid_t{2000});
    ASTIA_CHECK(mount.node_gid("/alias") == astia::gid_t{2000});
    ASTIA_CHECK(file->parent()->uid() == astia::uid_t{2000});
    ASTIA_CHECK(file->parent()->gid() == astia::gid_t{2000});

    ASTIA_CHECK(file->parent()->chown(astia::uid_t{3000}, astia::gid_t{3000}) == 0);
    ASTIA_CHECK(mount.node_uid("/owned") == astia::uid_t{3000});
    ASTIA_CHECK(mount.node_gid("/owned") == astia::gid_t{3000});
    ASTIA_CHECK(mount.node_uid("/alias") == astia::uid_t{3000});
    ASTIA_CHECK(mount.node_gid("/alias") == astia::gid_t{3000});
}

ASTIA_TEST(tmpfs_ownership_survives_rename) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto file = mount.open_sync("/before", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(file));

    ASTIA_CHECK(mount.chown_sync("/before", astia::uid_t{4000}, astia::gid_t{4001}) == 0);
    ASTIA_CHECK(mount.link_sync("/before", "/other") == 0);
    ASTIA_CHECK(mount.rename_sync("/before", "/after") == 0);

    ASTIA_CHECK(mount.node_uid("/after") == astia::uid_t{4000});
    ASTIA_CHECK(mount.node_gid("/after") == astia::gid_t{4001});
    ASTIA_CHECK(mount.node_uid("/other") == astia::uid_t{4000});

    ASTIA_CHECK(mount.chown_sync("/other", astia::uid_t{5000}, astia::gid_t{5001}) == 0);
    ASTIA_CHECK(mount.node_uid("/after") == astia::uid_t{5000});
    ASTIA_CHECK(mount.node_gid("/after") == astia::gid_t{5001});
    ASTIA_CHECK(mount.node_uid("/other") == astia::uid_t{5000});
}

ASTIA_TEST(tmpfs_ownership_is_per_directory_inode) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/dir", directory_attributes()) == 0);
    ASTIA_CHECK(mount.mkdir_sync("/dir/child", directory_attributes()) == 0);

    ASTIA_CHECK(mount.chown_sync("/dir", astia::uid_t{6000}, astia::gid_t{6001}) == 0);
    ASTIA_CHECK(mount.node_uid("/dir") == astia::uid_t{6000});
    ASTIA_CHECK(mount.node_gid("/dir") == astia::gid_t{6001});
    ASTIA_CHECK(mount.node_uid("/dir/child") == astia::uid_t{0});
    ASTIA_CHECK(mount.node_gid("/dir/child") == astia::gid_t{0});

    ASTIA_CHECK(mount.chown_sync("/dir/child", astia::uid_t{7000}, astia::gid_t{7001}) ==
                0);
    ASTIA_CHECK(mount.node_uid("/dir") == astia::uid_t{6000});
    ASTIA_CHECK(mount.node_uid("/dir/child") == astia::uid_t{7000});

    ASTIA_CHECK(mount.rename_sync("/dir", "/renamed") == 0);
    ASTIA_CHECK(mount.node_uid("/renamed") == astia::uid_t{6000});
    ASTIA_CHECK(mount.node_gid("/renamed") == astia::gid_t{6001});
    ASTIA_CHECK(mount.node_uid("/renamed/child") == astia::uid_t{7000});
    ASTIA_CHECK(mount.node_gid("/renamed/child") == astia::gid_t{7001});
}

ASTIA_TEST(tmpfs_chmod_verified_changes_the_named_inode) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto file = mount.open_sync("/file", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(file));

    const astia::u64 inode = mount.node_inode("/file");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(mount.chmod_verified_sync("/file", inode,
                                          astia::fs::file_permissions(0600)) == 0);
    ASTIA_CHECK(mount.node_mode("/file").permissions().raw() == 0600);
    ASTIA_CHECK(file->parent()->mode().permissions().raw() == 0600);

    ASTIA_CHECK(mount.link_sync("/file", "/alias") == 0);
    ASTIA_CHECK(mount.chmod_verified_sync("/alias", inode,
                                          astia::fs::file_permissions(0640)) == 0);
    ASTIA_CHECK(mount.node_mode("/file").permissions().raw() == 0640);
    ASTIA_CHECK(mount.node_mode("/alias").permissions().raw() == 0640);
}

ASTIA_TEST(tmpfs_chmod_verified_rejects_inode_mismatch) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(static_cast<bool>(
        mount.open_sync("/slot", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR)));
    ASTIA_CHECK(static_cast<bool>(
        mount.open_sync("/other", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR)));
    ASTIA_CHECK(mount.chmod_sync("/slot", astia::fs::file_permissions(0644)) == 0);
    ASTIA_CHECK(mount.chmod_sync("/other", astia::fs::file_permissions(0600)) == 0);

    const astia::u64 replacement = mount.node_inode("/other");

    ASTIA_CHECK(replacement != 0);
    ASTIA_CHECK(mount.chmod_verified_sync("/slot", replacement,
                                          astia::fs::file_permissions(0666)) == -EAGAIN);
    ASTIA_CHECK(mount.node_mode("/slot").permissions().raw() == 0644);
    ASTIA_CHECK(mount.node_mode("/other").permissions().raw() == 0600);
}

ASTIA_TEST(tmpfs_chmod_verified_changes_directory_mode) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/dir", directory_attributes()) == 0);

    const astia::u64 inode = mount.node_inode("/dir");

    ASTIA_CHECK(inode != 0);
    ASTIA_CHECK(
        mount.chmod_verified_sync("/dir", inode, astia::fs::file_permissions(0700)) == 0);
    ASTIA_CHECK(mount.node_mode("/dir").permissions().raw() == 0700);
}

ASTIA_TEST(tmpfs_chmod_verified_skips_zero_inode) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(static_cast<bool>(
        mount.open_sync("/plain", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR)));
    ASTIA_CHECK(
        mount.chmod_verified_sync("/plain", 0, astia::fs::file_permissions(0600)) == 0);
    ASTIA_CHECK(mount.node_mode("/plain").permissions().raw() == 0600);
}

ASTIA_TEST(tmpfs_ownership_mkdir_applies_creation_attributes) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/owned", directory_attributes(0750, astia::uid_t{8100},
                                                                astia::gid_t{8101})) ==
                0);
    ASTIA_CHECK(mount.node_mode("/owned").permissions().raw() == 0750);
    ASTIA_CHECK(mount.node_uid("/owned") == astia::uid_t{8100});
    ASTIA_CHECK(mount.node_gid("/owned") == astia::gid_t{8101});
}

ASTIA_TEST(tmpfs_ownership_mkfifo_applies_creation_attributes) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    const astia::fs::creation_attributes fifo{astia::fs::file_permissions{0640},
                                              astia::uid_t{8200}, astia::gid_t{8201}};

    ASTIA_CHECK(mount.mkfifo_sync("/control", fifo) == 0);
    ASTIA_CHECK(mount.node_type_sync("/control") == astia::fs::directory_fifo);
    ASTIA_CHECK(mount.node_mode("/control").permissions().raw() == 0640);
    ASTIA_CHECK(mount.node_uid("/control") == astia::uid_t{8200});
    ASTIA_CHECK(mount.node_gid("/control") == astia::gid_t{8201});
}

ASTIA_TEST(tmpfs_ownership_symlink_applies_creation_attributes) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.symlink_sync(
                    "/some/target", "/link",
                    symlink_attributes(astia::uid_t{8300}, astia::gid_t{8301})) == 0);
    ASTIA_CHECK(mount.node_type_sync("/link") == astia::fs::directory_lnk);
    ASTIA_CHECK(mount.node_mode("/link").permissions().raw() ==
                astia::fs::default_symlink_permissions.raw());
    ASTIA_CHECK(mount.node_uid("/link") == astia::uid_t{8300});
    ASTIA_CHECK(mount.node_gid("/link") == astia::gid_t{8301});
}

ASTIA_TEST(tmpfs_ownership_symlink_keeps_the_target_owner) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto victim = mount.open_sync("/victim", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(victim));
    ASTIA_CHECK(mount.chown_sync("/victim", astia::uid_t{3000}, astia::gid_t{3001}) == 0);

    // lchown semantics: the link is owned by its creator, and the object its
    // target names keeps its own owner.
    ASTIA_CHECK(mount.symlink_sync(
                    "/victim", "/link",
                    symlink_attributes(astia::uid_t{8400}, astia::gid_t{8401})) == 0);
    ASTIA_CHECK(mount.node_uid("/link") == astia::uid_t{8400});
    ASTIA_CHECK(mount.node_gid("/link") == astia::gid_t{8401});
    ASTIA_CHECK(mount.node_uid("/victim") == astia::uid_t{3000});
    ASTIA_CHECK(mount.node_gid("/victim") == astia::gid_t{3001});
    ASTIA_CHECK(mount.node_inode("/link") != mount.node_inode("/victim"));
}

ASTIA_TEST(tmpfs_ownership_symlink_refuses_replacement_without_chown) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto victim = mount.open_sync("/victim", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(victim));
    ASTIA_CHECK(mount.chown_sync("/victim", astia::uid_t{3000}, astia::gid_t{3001}) == 0);
    ASTIA_CHECK(mount.symlink_sync("/victim", "/slot", symlink_attributes()) == 0);

    ASTIA_CHECK(mount.symlink_sync("/elsewhere", "/slot",
                                   symlink_attributes(astia::uid_t{1000},
                                                      astia::gid_t{1000})) == -EEXIST);
    ASTIA_CHECK(mount.node_uid("/victim") == astia::uid_t{3000});
    ASTIA_CHECK(mount.node_gid("/victim") == astia::gid_t{3001});
    ASTIA_CHECK(mount.node_uid("/slot") == astia::uid_t{0});
    ASTIA_CHECK(mount.node_type_sync("/slot") == astia::fs::directory_lnk);

    char target[astia::fs::path_max]{};

    ASTIA_CHECK(mount.readlink_sync("/slot", target, sizeof target) == 7);
    ASTIA_CHECK(__builtin_strcmp(target, "/victim") == 0);
}

ASTIA_TEST(tmpfs_ownership_symlink_root_create_in_foreign_directory_keeps_root_owner) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/foreign", directory_attributes()) == 0);
    ASTIA_CHECK(mount.chown_sync("/foreign", astia::uid_t{2000}, astia::gid_t{2001}) ==
                0);

    ASTIA_CHECK(mount.symlink_sync("/elsewhere", "/foreign/root-made",
                                   symlink_attributes()) == 0);
    ASTIA_CHECK(mount.node_uid("/foreign/root-made") == astia::uid_t{0});
    ASTIA_CHECK(mount.node_gid("/foreign/root-made") == astia::gid_t{0});

    ASTIA_CHECK(mount.node_uid("/foreign") == astia::uid_t{2000});
    ASTIA_CHECK(mount.node_gid("/foreign") == astia::gid_t{2001});
}

ASTIA_TEST(tmpfs_ownership_mkdir_refuses_symlink_replacement_without_chown) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    auto victim = mount.open_sync("/victim", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(static_cast<bool>(victim));
    ASTIA_CHECK(mount.chown_sync("/victim", astia::uid_t{3000}, astia::gid_t{3001}) == 0);
    ASTIA_CHECK(mount.symlink_sync("/victim", "/slot", symlink_attributes()) == 0);

    ASTIA_CHECK(mount.mkdir_sync("/slot", directory_attributes(0755, astia::uid_t{1000},
                                                               astia::gid_t{1000})) ==
                -EEXIST);
    ASTIA_CHECK(mount.node_uid("/victim") == astia::uid_t{3000});
    ASTIA_CHECK(mount.node_gid("/victim") == astia::gid_t{3001});
    ASTIA_CHECK(mount.node_type_sync("/slot") == astia::fs::directory_lnk);
}

ASTIA_TEST(tmpfs_ownership_root_create_in_foreign_directory_keeps_root_owner) {
    initialize_runtime();

    astia::fs::filesystems::tmpfs_mount mount;

    ASTIA_CHECK(mount.mkdir_sync("/foreign", directory_attributes()) == 0);
    ASTIA_CHECK(mount.chown_sync("/foreign", astia::uid_t{2000}, astia::gid_t{2001}) ==
                0);

    ASTIA_CHECK(mount.mkdir_sync("/foreign/root-made", directory_attributes(0755)) == 0);
    ASTIA_CHECK(mount.node_uid("/foreign/root-made") == astia::uid_t{0});
    ASTIA_CHECK(mount.node_gid("/foreign/root-made") == astia::gid_t{0});

    ASTIA_CHECK(mount.node_uid("/foreign") == astia::uid_t{2000});
    ASTIA_CHECK(mount.node_gid("/foreign") == astia::gid_t{2001});
}
