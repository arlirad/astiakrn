#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct chmod_view : op_view {
        using op_view::op_view;

        int32_t fd_or_dirfd() const {
            return fd();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 permissions() const {
            return aux();
        }

        u32 flags() const {
            return op_flags();
        }
    };

    struct chmod : handler<chmod, opcode::chmod, chmod_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             chmod_view                        view,
                                             core::cltoken token) noexcept {
            auto* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            auto requested = mapper<fs::file_permissions>::from(
                view.address() == 0 ? view.permissions() & fs::file_permissions_mask
                                    : view.permissions());

            if (!requested.has_value)
                co_return -EINVAL;

            if (view.address() == 0) {
                auto mapped_fd = mapper<fd_t>::from(view.fd_or_dirfd());

                if (!mapped_fd.has_value)
                    co_return -EBADF;

                auto handle = current->descriptor(mapped_fd.value);
                if (!handle)
                    co_return -EBADF;

                if (!handle->parent())
                    co_return -ENOSYS;

                if (current->euid() != 0 &&
                    current->euid() != static_cast<u32>(handle->parent()->uid()))
                    co_return -EPERM;

                auto result = co_await handle->parent()->chmod_async(requested.value);

                co_return result ? static_cast<i32>(result.value)
                                 : static_cast<i32>(error_errno(result.error));
            }

            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            char resolved[fs::path_max];

            const bool follow_final = (view.flags() & STATX_NOFOLLOW) == 0;

            auto resolved_result =
                co_await resolve_at(current, view.fd_or_dirfd(), path, resolved,
                                    sizeof resolved, follow_final);

            const long resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<long>(error_errno(resolved_result.error));

            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            // Capture the identity and owner in one metadata read so the same
            // node the check authorizes is the one the backend changes.
            fs::node_metadata info{};

            auto info_result = co_await fs::node_info(resolved, info);

            if (!info_result || info_result.value < 0)
                co_return info_result&& info_result.value == -ENOENT ? -ENOENT : -EIO;

            const fs::node_identity checked      = {info.device, info.inode};
            const uid_t             existing_uid = info.uid;

            if (current->euid() != 0 && current->euid() != static_cast<u32>(existing_uid))
                co_return -EPERM;

            fs::events::chmod_checked::emit(resolved);

            auto result =
                co_await fs::chmod_verified(resolved, checked, requested.value, token);

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor chmod_descriptor = chmod::descriptor;
} // namespace astia::io::aio::operations
