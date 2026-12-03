/*
 * fchdir decides execute permission on the directory the descriptor is bound
 * to, against the caller's effective credentials.  The handle accessors are
 * the only metadata source: uid()/gid() read the same backing node as mode(),
 * so a decision cannot take its subject from parent().  A path-only handle
 * carries the metadata captured when it was built and is still checked; it
 * used to skip the decision entirely.  The boot image covers the syscall
 * surface (ENOTDIR, EBADF, getcwd); these tests pin the access policy itself.
 */

#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/mm/shptr.hpp>

#include "../src/proc/search_permission.hpp"
#include "support/test.hpp"

namespace astia::fs {
    open_file::~open_file() {}

    // The permission policy below reads uid()/gid()/mode(), never path().
    void open_file::set_path(const char*) {}

    file_mode open_file::mode() const {
        return _parent ? _parent->mode() : _mode;
    }
} // namespace astia::fs

namespace astia::proc {
    // The host test never runs process.cpp; only the credential policy is
    // under test, so the two setters write the fields can_search() reads.
    i64 process::seteuid(u32 value) {
        _euid = value;

        return 0;
    }

    i64 process::setegid(u32 value) {
        _egid = value;

        return 0;
    }
} // namespace astia::proc

namespace {
    using namespace astia;

    class directory_file final : public fs::file {
        public:
        directory_file(fs::file_mode mode, uid_t owner, gid_t group)
            : _mode(mode), _owner(owner), _group(group) {}

        fs::file_mode mode() const override {
            return _mode;
        }

        uid_t uid() const override {
            return _owner;
        }

        gid_t gid() const override {
            return _group;
        }

        u64 inode() const override {
            return _inode;
        }

        private:
        fs::file_mode _mode;
        uid_t         _owner;
        gid_t         _group;
        u64           _inode = 0;
    };

    alignas(proc::process) unsigned char caller_storage[sizeof(proc::process)]{};

    proc::process& caller(uid_t euid, gid_t egid) {
        auto& value = *reinterpret_cast<proc::process*>(caller_storage);

        (void) value.seteuid(euid.value);
        (void) value.setegid(egid.value);

        return value;
    }

    fs::file_mode directory_mode(u16 permissions) {
        return fs::file_mode(fs::file_type::directory, fs::file_permissions{permissions});
    }

    struct bound_directory {
        directory_file node;
        fs::open_file  handle;

        bound_directory(u16 permissions, uid_t owner, gid_t group)
            : node(directory_mode(permissions), owner, group),
              handle(mm::shptr<fs::file>::borrowed(&node), 0u) {}
    };
} // namespace

ASTIA_TEST(fchdir_owner_execute_allows_search) {
    auto& cred = caller(uid_t{1000}, gid_t{1000});

    bound_directory directory{0700, uid_t{1000}, gid_t{2000}};

    ASTIA_CHECK(directory.handle.uid() == uid_t{1000});
    ASTIA_CHECK(directory.handle.gid() == gid_t{2000});
    ASTIA_CHECK(proc::directory_searchable(cred, directory.handle));
}

ASTIA_TEST(fchdir_group_execute_allows_search) {
    auto& cred = caller(uid_t{1000}, gid_t{2000});

    bound_directory directory{0070, uid_t{3000}, gid_t{2000}};

    ASTIA_CHECK(proc::directory_searchable(cred, directory.handle));
}

ASTIA_TEST(fchdir_other_execute_allows_search) {
    auto& cred = caller(uid_t{1000}, gid_t{1000});

    bound_directory directory{0001, uid_t{3000}, gid_t{3000}};

    ASTIA_CHECK(proc::directory_searchable(cred, directory.handle));
}

ASTIA_TEST(fchdir_missing_execute_is_denied) {
    auto& cred = caller(uid_t{1000}, gid_t{1000});

    bound_directory directory{0704, uid_t{3000}, gid_t{3000}};

    ASTIA_CHECK(!proc::directory_searchable(cred, directory.handle));
}

ASTIA_TEST(fchdir_root_bypasses_missing_execute) {
    auto& cred = caller(uid_t{0}, gid_t{0});

    bound_directory owner_only{0704, uid_t{3000}, gid_t{3000}};
    bound_directory no_execute{0604, uid_t{3000}, gid_t{3000}};

    ASTIA_CHECK(proc::directory_searchable(cred, owner_only.handle));
    ASTIA_CHECK(proc::directory_searchable(cred, no_execute.handle));
}

ASTIA_TEST(fchdir_path_only_handle_still_checks_other_bits) {
    auto& cred = caller(uid_t{1000}, gid_t{1000});

    // A path-only handle has no backing node, so it carries no owner.  The
    // old code skipped the decision entirely; the other-permission bits now
    // still apply instead of the check disappearing with the backing node.
    fs::open_file denied{"/tmp/fchdir-access", directory_mode(0704)};

    ASTIA_CHECK(denied.uid() == uid_t{});
    ASTIA_CHECK(denied.gid() == gid_t{});
    ASTIA_CHECK(!proc::directory_searchable(cred, denied));

    fs::open_file allowed{"/tmp/fchdir-access", directory_mode(0711)};

    ASTIA_CHECK(proc::directory_searchable(cred, allowed));

    auto& root = caller(uid_t{0}, gid_t{0});

    ASTIA_CHECK(proc::directory_searchable(root, denied));
}
