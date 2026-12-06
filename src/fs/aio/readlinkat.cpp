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
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               readlinkat_view view, [[maybe_unused]] core::cltoken token) noexcept {
            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            auto* current = proc::current_process();

            char resolved[fs::path_max];

            if (!current)
                co_return -ESRCH;

            long resolve_rc = resolve_at_sync(current, view.dirfd(), path, resolved,
                                              sizeof resolved, false);
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            auto out = span<u8>::bytes(view.buffer(), view.capacity());

            if (!memory::user_span_writable_ok(out))
                co_return -EFAULT;

            // read_symlink_sync is a kernel/VFS API; never give it a raw
            // caller address.  The fixed path limit is also the VFS's
            // maximum link length, so an oversized user capacity is
            // harmless and cannot become a kernel stack allocation.
            char       target[fs::path_max]{};
            const u32  capacity = view.capacity() < sizeof target
                                      ? view.capacity()
                                      : static_cast<u32>(sizeof target);
            const long n        = fs::read_symlink_sync(resolved, target, capacity);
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
