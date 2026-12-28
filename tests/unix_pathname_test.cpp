#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/fs/mount.hpp>
#include <astia/mm/share.hpp>
#include <astia/strings.hpp>

#include "fs/node.hpp"
#include "support/test.hpp"

namespace astia::fs {
    namespace detail {
        u32 allocate_mount_device() {
            static u32 next = 1;

            return next++;
        }
    } // namespace detail

    namespace {
        struct test_mount final : mount {};

        struct test_endpoints {
            file first;
            file second;
            file third;
            file fourth;
        };

        test_mount     unix_test_mount;
        test_endpoints unix_test_endpoints;
    } // namespace

    mount* retain_mount_for_unix_path(const char*) {
        return &unix_test_mount;
    }

    void release_mount_reference(mount*) {}
} // namespace astia::fs

namespace {
    using namespace astia;

    namespace fs = astia::fs;

    constexpr const char* test_paths[] = {
        "/tmp/pathname-a", "/tmp/pathname-b", "/tmp/pathname-c", "/tmp/pathname-d",
        "/tmp/pathname-e", "/tmp/plain-a",    "/tmp/plain-b",
    };

    void reset_registry() {
        fs::unregister_vfs_socket(&fs::unix_test_endpoints.first);
        fs::unregister_vfs_socket(&fs::unix_test_endpoints.second);
        fs::unregister_vfs_socket(&fs::unix_test_endpoints.third);
        fs::unregister_vfs_socket(&fs::unix_test_endpoints.fourth);

        for (const char* path : test_paths) {
            fs::vfs_remove_socket(path, &fs::unix_test_mount, false);
        }
    }

    mm::shptr<fs::file> make_endpoint(fs::file& endpoint) {
        return mm::shptr<fs::file>::borrowed(&endpoint);
    }

    bool lookup_endpoint(const char* path, const mm::shptr<fs::file>& expected) {
        mm::shptr<fs::file> found;

        return fs::lookup_vfs_socket(path, found) == 0 && found.get() == expected.get();
    }

    bool lookup_missing(const char* path) {
        mm::shptr<fs::file> found;

        return fs::lookup_vfs_socket(path, found) == -ENOENT;
    }

    bool register_endpoint(const char* path, const mm::shptr<fs::file>& endpoint) {
        return fs::register_vfs_socket(path, endpoint, astia::uid_t{0},
                                       astia::gid_t{0}) == 0;
    }
} // namespace

ASTIA_TEST(unix_pathname_rename_moves_lookup_and_release) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    ASTIA_CHECK(static_cast<bool>(endpoint));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", endpoint));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-a", endpoint));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-a", "/tmp/pathname-b",
                                      &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", endpoint));

    fs::unregister_vfs_socket(endpoint.get());

    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
    ASTIA_CHECK(lookup_missing("/tmp/pathname-b"));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-b", endpoint));
}

ASTIA_TEST(unix_pathname_rename_releases_old_name) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(static_cast<bool>(first));
    ASTIA_CHECK(static_cast<bool>(second));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", first));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-a", "/tmp/pathname-b",
                                      &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", second));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-a", second));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", first));

    fs::unregister_vfs_socket(first.get());
    fs::unregister_vfs_socket(second.get());
}

ASTIA_TEST(unix_pathname_rename_replaces_target_registration) {
    reset_registry();

    auto source = make_endpoint(fs::unix_test_endpoints.first);
    auto target = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(static_cast<bool>(source));
    ASTIA_CHECK(static_cast<bool>(target));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", source));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-b", target));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-a", "/tmp/pathname-b",
                                      &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", source));

    fs::unregister_vfs_socket(target.get());

    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", source));

    fs::unregister_vfs_socket(source.get());

    ASTIA_CHECK(lookup_missing("/tmp/pathname-b"));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-b", target));
    fs::unregister_vfs_socket(target.get());
}

ASTIA_TEST(unix_pathname_rename_of_unregistered_path_is_unaffected) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    ASTIA_CHECK(static_cast<bool>(endpoint));
    ASTIA_CHECK(
        fs::vfs_rename_socket("/tmp/plain-a", "/tmp/plain-b", &fs::unix_test_mount) == 0);
    ASTIA_CHECK(register_endpoint("/tmp/plain-b", endpoint));
    ASTIA_CHECK(lookup_endpoint("/tmp/plain-b", endpoint));
    fs::unregister_vfs_socket(endpoint.get());
}

ASTIA_TEST(unix_pathname_directory_rename_moves_descendants) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);
    auto third  = make_endpoint(fs::unix_test_endpoints.third);
    auto fourth = make_endpoint(fs::unix_test_endpoints.fourth);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/sock-a", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/sock-b", second));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/nested/sock-c", third));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-dir-a", "/tmp/pathname-dir-b",
                                      &fs::unix_test_mount) == 2);

    ASTIA_CHECK(lookup_missing("/tmp/pathname-dir-a/sock-a"));
    ASTIA_CHECK(lookup_missing("/tmp/pathname-dir-a/sock-b"));
    ASTIA_CHECK(lookup_missing("/tmp/pathname-dir-a/nested/sock-c"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/sock-a", first));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/sock-b", second));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/nested/sock-c", third));
    ASTIA_CHECK(fs::vfs_socket_type("/tmp/pathname-dir-b/sock-a", &fs::unix_test_mount) ==
                fs::directory_sock);

    // A bind racing into the moved name observes the post-rename registry.
    ASTIA_CHECK(fs::register_vfs_socket("/tmp/pathname-dir-b/sock-a", fourth, uid_t{0},
                                        gid_t{0}) == -EADDRINUSE);
    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-b/sock-d", fourth));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/sock-d", fourth));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/sock-a", first));
}

ASTIA_TEST(unix_pathname_nested_directory_rename_tracks_parents) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-outer/inner/sock", endpoint));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-outer", "/tmp/pathname-outer2",
                                      &fs::unix_test_mount) == 2);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-outer2/inner/sock", endpoint));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-outer2", "/tmp/pathname-final",
                                      &fs::unix_test_mount) == 2);
    ASTIA_CHECK(lookup_missing("/tmp/pathname-outer2/inner/sock"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-final/inner/sock", endpoint));
}

ASTIA_TEST(unix_pathname_directory_rename_respects_component_boundary) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/sock-a", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-ab/sock", second));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-dir-a", "/tmp/pathname-dir-c",
                                      &fs::unix_test_mount) == 2);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-c/sock-a", first));
    ASTIA_CHECK(lookup_missing("/tmp/pathname-dir-a/sock-a"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-ab/sock", second));
}

ASTIA_TEST(unix_pathname_directory_rename_without_entries_is_noop) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-unrelated/sock", first));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-empty-a", "/tmp/pathname-empty-b",
                                      &fs::unix_test_mount) == 0);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-unrelated/sock", first));
    ASTIA_CHECK(lookup_missing("/tmp/pathname-empty-b"));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-empty-b/sock", second));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-empty-b/sock", second));
}

ASTIA_TEST(unix_pathname_directory_rename_rejects_occupied_target) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-src/sock", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-target/sock", second));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-src", "/tmp/pathname-target",
                                      &fs::unix_test_mount) == -ENOTEMPTY);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-src/sock", first));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-target/sock", second));
}

ASTIA_TEST(unix_pathname_directory_rename_rejects_file_target) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-file", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-src/sock", second));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-src", "/tmp/pathname-file",
                                      &fs::unix_test_mount) == -ENOTDIR);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-file", first));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-src/sock", second));
}

ASTIA_TEST(unix_pathname_directory_rename_restore_undoes_keys) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/sock-a", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/nested/sock-b", second));

    fs::unix_rename_record record;

    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-dir-a", "/tmp/pathname-dir-b",
                                      &fs::unix_test_mount, &record) == 2);
    ASTIA_CHECK(record.count == 2);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/sock-a", first));

    fs::vfs_restore_socket("/tmp/pathname-dir-b", "/tmp/pathname-dir-a",
                           &fs::unix_test_mount, record);

    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-a/sock-a", first));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-a/nested/sock-b", second));
    ASTIA_CHECK(lookup_missing("/tmp/pathname-dir-b/sock-a"));
}

ASTIA_TEST(unix_pathname_socket_rename_still_skips_backend) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    ASTIA_CHECK(register_endpoint("/tmp/pathname-dir-a/sock-a", endpoint));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-dir-a/sock-a",
                                      "/tmp/pathname-dir-a/sock-z",
                                      &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_missing("/tmp/pathname-dir-a/sock-a"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-a/sock-z", endpoint));
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/pathname-dir-a", "/tmp/pathname-dir-b",
                                      &fs::unix_test_mount) == 2);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-dir-b/sock-z", endpoint));
}

ASTIA_TEST(vfs_socket_nodes_enumerate_sorted_children) {
    reset_registry();

    auto first  = make_endpoint(fs::unix_test_endpoints.first);
    auto second = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(register_vfs_socket("/tmp/pathname-readdir/zeta", first, uid_t{0},
                                    gid_t{0}) == 0);
    ASTIA_CHECK(register_vfs_socket("/tmp/pathname-readdir/alpha", second, uid_t{0},
                                    gid_t{0}) == 0);

    char name[32]{};

    fs::file_type type = fs::directory_unknown;

    ASTIA_CHECK(vfs_read_socket_directory("/tmp/pathname-readdir", &fs::unix_test_mount,
                                          0, astia::span<char>(name, sizeof name), &type,
                                          nullptr) == 1);
    ASTIA_CHECK(string_equal(name, "alpha"));
    ASTIA_CHECK(type == fs::directory_sock);

    ASTIA_CHECK(vfs_read_socket_directory("/tmp/pathname-readdir", &fs::unix_test_mount,
                                          1, astia::span<char>(name, sizeof name), &type,
                                          nullptr) == 1);
    ASTIA_CHECK(string_equal(name, "zeta"));
}

ASTIA_TEST(vfs_socket_node_generation_survives_name_reuse) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    u64 first_generation  = 0;
    u64 second_generation = 0;

    ASTIA_CHECK(fs::register_vfs_socket("/tmp/pathname-generation", endpoint, uid_t{0},
                                        gid_t{0}, &first_generation) == 0);
    ASTIA_CHECK(fs::vfs_remove_socket("/tmp/pathname-generation", &fs::unix_test_mount,
                                      false) == 1);
    ASTIA_CHECK(fs::register_vfs_socket("/tmp/pathname-generation", endpoint, uid_t{0},
                                        gid_t{0}, &second_generation) == 0);
    ASTIA_CHECK(first_generation != second_generation);

    fs::unregister_vfs_socket(endpoint.get(), first_generation);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-generation", endpoint));

    fs::unregister_vfs_socket(endpoint.get(), second_generation);
}

ASTIA_TEST(unix_pathname_stale_release_keeps_reused_name) {
    reset_registry();

    auto stale  = make_endpoint(fs::unix_test_endpoints.first);
    auto reused = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(static_cast<bool>(stale));
    ASTIA_CHECK(static_cast<bool>(reused));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", stale));
    ASTIA_CHECK(fs::vfs_remove_socket("/tmp/pathname-a", &fs::unix_test_mount, false) ==
                1);
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", reused));

    fs::unregister_vfs_socket(stale.get());

    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-a", reused));

    fs::unregister_vfs_socket(reused.get());

    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
}
