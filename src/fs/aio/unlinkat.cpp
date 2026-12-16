#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct unlinkat_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 flags() const {
            return op_flags();
        }
    };

    struct unlinkat : handler<unlinkat, opcode::unlinkat, unlinkat_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             unlinkat_view                     view,
                                             core::cltoken token) noexcept {
            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            auto* current = proc::current_process();

            char resolved[fs::path_max];

            if (current == nullptr)
                co_return -ESRCH;

            auto resolved_result = co_await resolve_at(current, view.dirfd(), path,
                                                       resolved, sizeof resolved, false);

            const long resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<long>(error_errno(resolved_result.error));
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            // The identity is captured once, from the resolution the checks
            // below use.  The removal must bind this same node; a name that
            // changed after the checks fails with -EAGAIN.
            auto checked_result = co_await fs::node_identity_of(resolved);

            const fs::node_identity checked =
                checked_result ? checked_result.value : fs::node_identity{};

            auto writable = co_await parent_writable(current, resolved);

            if (!writable || !writable.value)
                co_return -EACCES;

            auto sticky = co_await sticky_directory_allows(current, resolved);

            if (!sticky || !sticky.value)
                co_return -EPERM;

            fs::events::unlink_checked::emit(resolved);

            auto result = co_await fs::remove_path_verified(
                resolved, (view.flags() & UNLINKAT_REMOVEDIR) != 0, checked, token);

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor unlinkat_descriptor = unlinkat::descriptor;
} // namespace astia::io::aio::operations
