#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct chown_view : op_view {
        using op_view::op_view;

        int32_t fd_or_dirfd() const {
            return fd();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 owner() const {
            return aux();
        }

        u64 group() const {
            return offset();
        }

        u32 nofollow_flags() const {
            return op_flags();
        }
    };

    struct chown : handler<chown, opcode::chown, chown_view> {
        static constexpr u32 unchanged_id = 0xffffffffu;

        static constexpr bool is_unchanged(u32 raw) noexcept {
            return raw == unchanged_id;
        }

        static constexpr bool is_unchanged(u64 raw) noexcept {
            return raw == static_cast<u64>(unchanged_id) ||
                   raw == static_cast<u64>(static_cast<i64>(-1));
        }

        static bool may_change(proc::process* current, uid_t existing_uid,
                               bool owner_unchanged, uid_t owner, bool group_unchanged,
                               gid_t group) noexcept {
            if (current->euid() == 0)
                return true;

            if (current->euid() != static_cast<u32>(existing_uid))
                return false;

            if (!owner_unchanged && owner != existing_uid)
                return false;

            if (!group_unchanged && !current->in_group(group))
                return false;

            return true;
        }

        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             chown_view                        view,
                                             core::cltoken token) noexcept {
            auto* current = proc::current_process();

            const bool owner_unchanged = is_unchanged(view.owner());
            const bool group_unchanged = is_unchanged(static_cast<u64>(view.group()));

            uid_t owner{};
            gid_t group{};

            if (!owner_unchanged) {
                auto mapped = mapper<uid_t>::from(static_cast<i64>(view.owner()));

                if (!mapped.has_value)
                    co_return -EINVAL;

                owner = mapped.value;
            }

            if (!group_unchanged) {
                auto mapped = mapper<gid_t>::from(static_cast<i64>(view.group()));

                if (!mapped.has_value)
                    co_return -EINVAL;

                group = mapped.value;
            }

            if (current == nullptr)
                co_return -ESRCH;

            if (view.address() == 0 && view.fd_or_dirfd() >= 0) {
                auto mapped_fd = mapper<fd_t>::from(view.fd_or_dirfd());

                if (!mapped_fd.has_value)
                    co_return -EBADF;

                auto handle = current->descriptor(mapped_fd.value);
                if (!handle)
                    co_return -EBADF;

                const char* const path_only = path_only_path(*handle);

                if (!handle->parent() && path_only == nullptr)
                    co_return -ENOSYS;

                // The identity is captured once, before the ownership read
                // the checks use.  The backend must change this same node; a
                // name that changed after the checks fails with -EAGAIN.
                fs::node_identity checked{};

                if (path_only != nullptr) {
                    auto identity = co_await fs::node_identity_of(path_only);
                    if (identity)
                        checked = identity.value;
                }

                const uid_t existing_uid = handle_uid(*handle);
                const gid_t existing_gid = handle_gid(*handle);
                const uid_t target_uid   = owner_unchanged ? existing_uid : owner;
                const gid_t target_gid   = group_unchanged ? existing_gid : group;

                if (!may_change(current, existing_uid, owner_unchanged, owner,
                                group_unchanged, group))
                    co_return -EPERM;

                if (handle->parent()) {
                    auto result =
                        co_await handle->parent()->chown_async(target_uid, target_gid);

                    co_return result ? static_cast<i32>(result.value)
                                     : static_cast<i32>(error_errno(result.error));
                }

                fs::events::chown_checked::emit(path_only);

                auto result = co_await fs::chown_verified(path_only, checked, target_uid,
                                                          target_gid, token);

                co_return result ? static_cast<i32>(result.value)
                                 : static_cast<i32>(error_errno(result.error));
            }

            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            char       resolved[fs::path_max];
            const bool follow_final = (view.nofollow_flags() & STATX_NOFOLLOW) == 0;

            auto resolved_result =
                co_await resolve_at(current, view.fd_or_dirfd(), path, resolved,
                                    sizeof resolved, follow_final);

            const long resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<long>(error_errno(resolved_result.error));

            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            // Capture the identity and owners in one metadata read so the same
            // node the checks authorize is the one the backend changes.
            fs::node_metadata info{};

            auto info_result = co_await fs::node_info(resolved, info);

            if (!info_result || info_result.value < 0)
                co_return info_result&& info_result.value == -ENOENT ? -ENOENT : -EIO;

            const fs::node_identity checked      = {info.device, info.inode};
            const uid_t             existing_uid = info.uid;
            const gid_t             existing_gid = info.gid;
            const uid_t             target_uid   = owner_unchanged ? existing_uid : owner;
            const gid_t             target_gid   = group_unchanged ? existing_gid : group;

            if (!may_change(current, existing_uid, owner_unchanged, owner,
                            group_unchanged, group))
                co_return -EPERM;

            fs::events::chown_checked::emit(resolved);

            auto result = co_await fs::chown_verified(resolved, checked, target_uid,
                                                      target_gid, token);

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor chown_descriptor = chown::descriptor;
} // namespace astia::io::aio::operations
