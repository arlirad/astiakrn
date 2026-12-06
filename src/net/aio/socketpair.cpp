#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct socketpair_view : op_view {
        using op_view::op_view;
    };

    struct socketpair : handler<socketpair, opcode::socketpair, socketpair_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               socketpair_view view, [[maybe_unused]] core::cltoken token) noexcept {
            if (view.fd() != AF_UNIX)
                co_return -EAFNOSUPPORT;

            if (view.aux() != 0)
                co_return -EPROTONOSUPPORT;

            if (view.op_flags() != SOCK_STREAM && view.op_flags() != SOCK_DGRAM)
                co_return -EPROTOTYPE;

            if (view.length() != 2 * sizeof(i32))
                co_return -EINVAL;

            if (!memory::user_span_writable_ok_for(
                    proc::current_process(),
                    span<u8>::bytes(view.address(), view.length())))
                co_return -EFAULT;

            proc::process* current = proc::current_process();
            if (!current)
                co_return -ESRCH;

            mm::shptr<fs::open_file> a, b;

            long rc = fs::unix_socketpair(a, b, view.op_flags());
            if (rc < 0)
                co_return (i32) rc;

            const auto first = current->allocate_descriptor(a);
            if (!first)
                co_return -EMFILE;

            const auto second = current->allocate_descriptor(b);
            if (!second) {
                current->clear_descriptor(first.value);

                co_return -EMFILE;
            }

            i32 fds[2] = {first.value.value, second.value.value};

            if (!memory::copy_out(span<u8>::bytes(view.address(), view.length()), fds)) {
                current->clear_descriptor(fd_t{first.value.value});
                current->clear_descriptor(fd_t{second.value.value});

                co_return -EFAULT;
            }

            co_return 0;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor socketpair_descriptor = socketpair::descriptor;
} // namespace astia::io::aio::operations
