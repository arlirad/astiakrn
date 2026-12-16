#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct readlinkat_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u64 buffer() const {
            return offset();
        }

        u32 capacity() const {
            return length();
        }
    };

    struct readlinkat : handler<readlinkat, opcode::readlinkat, readlinkat_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             readlinkat_view                   view,
                                             core::cltoken token) noexcept {
            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            auto* current = proc::current_process();

            char resolved[fs::path_max];

            if (!current)
                co_return -ESRCH;

            auto resolved_result = co_await resolve_at(
                current, view.dirfd(), path, resolved, sizeof resolved, false, token);

            const long resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<long>(error_errno(resolved_result.error));
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            auto out = span<u8>::bytes(view.buffer(), view.capacity());

            if (!memory::user_span_writable_ok(out))
                co_return -EFAULT;

            // read_symlink_sync is a kernel/VFS API; never give it a raw
            // caller address.  The fixed path limit is also the VFS's
            // maximum link length, so an oversized user capacity is
            // harmless and cannot become a kernel stack allocation.
            char      target[fs::path_max]{};
            const u32 capacity = view.capacity() < sizeof target
                                     ? view.capacity()
                                     : static_cast<u32>(sizeof target);

            auto link_result =
                co_await fs::read_symlink(resolved, target, capacity, token);

            const long n = link_result
                               ? link_result.value
                               : static_cast<long>(error_errno(link_result.error));
            if (n < 0)
                co_return (i32) n;

            if (n != 0 &&
                !memory::copy_out(span<u8>::bytes(view.buffer(), static_cast<usz>(n)),
                                  target))
                co_return -EFAULT;

            co_return (i32) n;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor readlinkat_descriptor = readlinkat::descriptor;
} // namespace astia::io::aio::operations
