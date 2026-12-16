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
            auto* current = proc::current_process();
            if (!current)
                co_return -ESRCH;

            char resolved[fs::path_max];

            const auto resolved_rc =
                co_await resolve_user_path_at(current, view.dirfd(), view.path(),
                                              resolved, sizeof resolved, false, token);
            if (!resolved_rc)
                co_return -EIO;

            if (resolved_rc.value < 0)
                co_return static_cast<i32>(resolved_rc.value);

            auto out = span<u8>::bytes(view.buffer(), view.capacity());

            if (!memory::user_span_writable_ok(out))
                co_return -EFAULT;

            // The fixed path limit is also the VFS's maximum link length, so
            // an oversized user capacity is harmless.
            const auto copied = co_await copy_symlink_to_user(resolved, view.buffer(),
                                                              view.capacity(), token);

            co_return copied ? static_cast<i32>(copied.value) : -EIO;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor readlinkat_descriptor = readlinkat::descriptor;
} // namespace astia::io::aio::operations
