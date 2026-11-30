#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/fs/mount.hpp>
#include <astia/mm/share.hpp>
#include <astia/strings.hpp>

#include "fs/unix_pathname.hpp"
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
        for (const char* path : test_paths) {
            fs::remove_unix_path(path, &fs::unix_test_mount, false);
        }
    }

    mm::shptr<fs::file> make_endpoint(fs::file& endpoint) {
        return mm::shptr<fs::file>::borrowed(&endpoint);
    }

    bool lookup_endpoint(const char* path, const mm::shptr<fs::file>& expected) {
        mm::shptr<fs::file> found;

        return fs::lookup_unix_path(path, found) == 0 && found.get() == expected.get();
    }

    bool lookup_missing(const char* path) {
        mm::shptr<fs::file> found;

        return fs::lookup_unix_path(path, found) == -ENOENT;
    }

    bool register_endpoint(const char* path, const mm::shptr<fs::file>& endpoint) {
        return fs::register_unix_path(path, endpoint, astia::uid_t{0}, astia::gid_t{0}) ==
               0;
    }
} // namespace

ASTIA_TEST(unix_pathname_rename_moves_lookup_and_release) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    ASTIA_CHECK(static_cast<bool>(endpoint));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", endpoint));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-a", endpoint));
    ASTIA_CHECK(fs::rename_unix_path("/tmp/pathname-a", "/tmp/pathname-b",
                                     &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", endpoint));

    fs::unregister_unix_path(endpoint.get());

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
    ASTIA_CHECK(fs::rename_unix_path("/tmp/pathname-a", "/tmp/pathname-b",
                                     &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", first));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", second));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-a", second));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", first));

    fs::unregister_unix_path(first.get());
    fs::unregister_unix_path(second.get());
}

ASTIA_TEST(unix_pathname_rename_replaces_target_registration) {
    reset_registry();

    auto source = make_endpoint(fs::unix_test_endpoints.first);
    auto target = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(static_cast<bool>(source));
    ASTIA_CHECK(static_cast<bool>(target));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", source));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-b", target));
    ASTIA_CHECK(fs::rename_unix_path("/tmp/pathname-a", "/tmp/pathname-b",
                                     &fs::unix_test_mount) == 1);
    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", source));

    fs::unregister_unix_path(target.get());

    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-b", source));

    fs::unregister_unix_path(source.get());

    ASTIA_CHECK(lookup_missing("/tmp/pathname-b"));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-b", target));
    fs::unregister_unix_path(target.get());
}

ASTIA_TEST(unix_pathname_rename_of_unregistered_path_is_unaffected) {
    reset_registry();

    auto endpoint = make_endpoint(fs::unix_test_endpoints.first);

    ASTIA_CHECK(static_cast<bool>(endpoint));
    ASTIA_CHECK(
        fs::rename_unix_path("/tmp/plain-a", "/tmp/plain-b", &fs::unix_test_mount) == 0);
    ASTIA_CHECK(register_endpoint("/tmp/plain-b", endpoint));
    ASTIA_CHECK(lookup_endpoint("/tmp/plain-b", endpoint));
    fs::unregister_unix_path(endpoint.get());
}

ASTIA_TEST(unix_pathname_stale_release_keeps_reused_name) {
    reset_registry();

    auto stale  = make_endpoint(fs::unix_test_endpoints.first);
    auto reused = make_endpoint(fs::unix_test_endpoints.second);

    ASTIA_CHECK(static_cast<bool>(stale));
    ASTIA_CHECK(static_cast<bool>(reused));
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", stale));
    ASTIA_CHECK(fs::remove_unix_path("/tmp/pathname-a", &fs::unix_test_mount, false) ==
                1);
    ASTIA_CHECK(register_endpoint("/tmp/pathname-a", reused));

    fs::unregister_unix_path(stale.get());

    ASTIA_CHECK(lookup_endpoint("/tmp/pathname-a", reused));

    fs::unregister_unix_path(reused.get());

    ASTIA_CHECK(lookup_missing("/tmp/pathname-a"));
}
