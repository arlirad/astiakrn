#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        bool access_allowed(const proc::process& cred, const fs::file_mode& mode,
                            uid_t owner, gid_t group, fs::access_mode access) {
            if (access == fs::access_mode::invalid)
                return false;

            if ((access == fs::access_mode::write_only ||
                 access == fs::access_mode::read_write) &&
                !cred.can_access(mode, owner, group, fs::permission_bits::write))
                return false;

            if ((access == fs::access_mode::read_only ||
                 access == fs::access_mode::read_write) &&
                !cred.can_access(mode, owner, group, fs::permission_bits::read))
                return false;

            return true;
        }
    } // namespace

    struct openat_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        u32 open_flags() const {
            return op_flags();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 mode() const {
            return aux();
        }
    };

    struct openat : handler<openat, opcode::openat, openat_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             openat_view                       view,
                                             core::cltoken token) noexcept {
            // O_ACCMODE value 3 is reserved; reject it before touching the
            // pathname or the namespace so it never behaves like O_RDWR.
            const fs::access_mode access = fs::access_mode_from_flags(view.open_flags());

            if (access == fs::access_mode::invalid)
                co_return -EINVAL;

            // The pathname is user memory: copy it into the kernel rather
            // than letting the VFS walk a raw user pointer.
            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            // A directory-only open cannot also demand creation: the create
            // branch publishes regular files, so the combination is invalid
            // regardless of whether the target already exists.
            if ((view.open_flags() & (ASTIA_AIO_O_DIRECTORY | ASTIA_AIO_O_CREAT)) ==
                (ASTIA_AIO_O_DIRECTORY | ASTIA_AIO_O_CREAT))
                co_return -EINVAL;

            auto* current = proc::current_process();

            char resolved[fs::path_max];

            if (current == nullptr)
                co_return -EINVAL;

            // O_CREAT|O_EXCL must observe the final component itself: an
            // existing symlink is the conflict, never a path to create
            // through.
            const bool exclusive = (view.open_flags() & ASTIA_AIO_O_CREAT) != 0 &&
                                   (view.open_flags() & ASTIA_AIO_O_EXCL) != 0;
            const bool nofollow = (view.open_flags() & ASTIA_AIO_O_NOFOLLOW) != 0;

            auto resolved_result = co_await resolve_at(
                current, view.dirfd() == -1 ? AT_FDCWD : view.dirfd(), path, resolved,
                sizeof resolved, !(exclusive || nofollow), token);

            const long resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<long>(error_errno(resolved_result.error));
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            if (nofollow) {
                auto final_type = co_await fs::node_type(resolved);

                if (final_type && final_type.value == fs::directory_lnk)
                    co_return -ELOOP;
            }

            if (resolved[0] == '/' && resolved[1] == 'd' && resolved[2] == 'e' &&
                resolved[3] == 'v' && resolved[4] == '/' && resolved[5] == 't' &&
                resolved[6] == 't' && resolved[7] == 'y' && resolved[8] == '\0' &&
                !proc::has_controlling_terminal())
                co_return -ENXIO;

            fs::node_metadata existing_info{};

            auto existing_result = co_await fs::node_info(resolved, existing_info);

            const bool exists = existing_result && existing_result.value == 0;

            const fs::file_mode existing_mode =
                exists ? existing_info.mode : fs::file_mode{};

            if (exclusive && existing_mode.exists())
                co_return -EEXIST;

            if (existing_mode.exists() && existing_mode.is_directory() &&
                (view.open_flags() & ASTIA_AIO_O_DIRECTORY) == 0)
                co_return -EISDIR;

            if (existing_mode.exists()) {
                const long directory_error =
                    fs::directory_open_error(existing_mode, view.open_flags());
                if (directory_error != 0)
                    co_return static_cast<i32>(directory_error);
            }

            if (existing_mode.exists() && !existing_mode.is_directory() &&
                (view.open_flags() & ASTIA_AIO_O_DIRECTORY) != 0)
                co_return -ENOTDIR;

            if (!existing_mode.exists() && (view.open_flags() & ASTIA_AIO_O_CREAT) == 0)
                co_return -ENOENT;

            // A create or write on an immutable mount is a read-only failure,
            // not a missing path.  The mount's open() has no create branch, so
            // without this a new file under /bin would surface as ENOENT.
            const bool needs_mutation =
                (view.open_flags() &
                 (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR | ASTIA_AIO_O_TRUNC)) != 0 ||
                (!existing_mode.exists() && (view.open_flags() & ASTIA_AIO_O_CREAT) != 0);

            if (needs_mutation && fs::read_only_path(resolved))
                co_return -EROFS;

            if (!existing_mode.exists() && (view.open_flags() & ASTIA_AIO_O_CREAT) != 0) {
                auto writable = co_await parent_writable(current, resolved);

                if (!writable || !writable.value)
                    co_return -EACCES;
            }

            // The identity is captured once, from the resolution the checks
            // above used.  The backend must bind this same node; a name that
            // changed after the checks fails with -EAGAIN.
            const fs::node_identity checked =
                exists ? fs::node_identity{existing_info.device, existing_info.inode}
                       : fs::node_identity{};

            const uid_t existing_uid = exists ? existing_info.uid : uid_t{};
            const gid_t existing_gid = exists ? existing_info.gid : gid_t{};

            if (existing_mode.exists() &&
                !access_allowed(*current, existing_mode, existing_uid, existing_gid,
                                access))
                co_return -EACCES;

            fs::events::open_checked::emit(resolved);

            long open_error = 0;

            const bool creating =
                !existing_mode.exists() && (view.open_flags() & ASTIA_AIO_O_CREAT) != 0;

            optional<mm::shptr<fs::open_file>> opened;

            if (existing_mode.is_directory()) {
                opened = co_await fs::open_directory_verified(resolved, checked,
                                                              &open_error, token);
            }
            else if (creating) {
                const auto requested = mapper<fs::file_permissions>::from(view.mode());

                if (!requested.has_value)
                    co_return -EINVAL;

                const fs::creation_attributes attributes{
                    fs::apply_umask(requested.value, current->umask()),
                    uid_t{current->euid()}, gid_t{current->egid()}};

                opened = co_await fs::open_creating_verified(
                    resolved, view.open_flags(), checked, attributes, &open_error, token);
            }
            else {
                opened = co_await fs::open_verified(resolved, view.open_flags(), checked,
                                                    &open_error, token);
            }

            mm::shptr<fs::open_file> handle =
                opened ? opened.value : mm::shptr<fs::open_file>{};
            if (!handle)
                co_return open_error != 0 ? static_cast<i32>(open_error)
                                          : (creating ? -EIO : -ENOENT);

            // The decisive check runs on the object that was actually bound,
            // so a metadata read that raced the replacement cannot authorize
            // a different node.
            auto* cred = proc::current_process();
            if (cred == nullptr)
                co_return -ESRCH;

            if (!creating && !access_allowed(*cred, handle->mode(), handle_uid(*handle),
                                             handle_gid(*handle), access))
                co_return -EACCES;

            current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            const auto installed = current->allocate_descriptor(
                handle, (view.open_flags() & ASTIA_AIO_O_CLOEXEC) != 0
                            ? static_cast<u32>(ASTIA_FD_CLOEXEC)
                            : 0u);

            co_return installed ? installed.value.value : -EMFILE;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor openat_descriptor = openat::descriptor;
} // namespace astia::io::aio::operations
