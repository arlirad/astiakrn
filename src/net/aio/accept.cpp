#include "../../io/aio/handler.hpp"
#include "../../io/aio/runner.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        /// The Unix backend installs the descriptor inside accept_async()
        /// before it hands back the peer address, so a failure after that
        /// point has to undo an installation the caller never saw.  The
        /// guard covers both shapes: an fd the backend already installed and
        /// a handle this operation installed itself.
        class accepted_descriptor_rollback final {
            public:
            accepted_descriptor_rollback(proc::process& owner, fs::accepted& accepted)
                : _owner(owner), _accepted(accepted) {}

            ~accepted_descriptor_rollback() {
                if (!_committed)
                    release();
            }

            accepted_descriptor_rollback(const accepted_descriptor_rollback&) = delete;
            accepted_descriptor_rollback&
            operator=(const accepted_descriptor_rollback&) = delete;

            void commit() {
                _committed = true;
            }

            private:
            void release() {
                if (_accepted.fd >= 0)
                    (void) _owner.clear_descriptor(fd_t{static_cast<i32>(_accepted.fd)});

                _accepted.handle = {};
                _accepted.fd     = -1;
            }

            proc::process& _owner;
            fs::accepted&  _accepted;
            bool           _committed = false;
        };
    } // namespace

    struct accept_view : op_view {
        using op_view::op_view;
    };

    struct accept : handler<accept, opcode::accept, accept_view> {
        static core::task<aio_result> invoke(ring::ring_slot&              slot,
                                             [[maybe_unused]] astia_rings* ring,
                                             accept_view                   view,
                                             core::cltoken token) noexcept {
            // The ring slot names the process that submitted the SQE.  This
            // coroutine can resume from another context (a detached
            // completion drained by a foreign ready-queue poll), where
            // current_process() is null: the owner must come from the slot,
            // never from the resuming thread.
            auto* current = slot.owner.get();
            if (current == nullptr)
                co_return -ESRCH;

            auto handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            auto* stream = stream_for(handle);
            if (stream == nullptr)
                co_return -EOPNOTSUPP;

            const auto address =
                memory::user_ptr<astia_sockaddr>(view.address()).validate();

            if (view.address() != 0) {
                if (!address ||
                    !memory::user_span_writable_ok_for(current, address.value.bytes()))
                    co_return -EFAULT;
            }

            astia::atomic<bool>* seal = runner::result_seal(slot, token);

            const auto result = co_await stream->accept(token);
            if (!result)
                co_return static_cast<i32>(error_errno(result.error));

            fs::accepted accepted = result.value;

            accepted_descriptor_rollback rollback(*current, accepted);

            if (accepted.handle) {
                auto accepted_handle =
                    mm::share<fs::open_file>(accepted.handle, ASTIA_AIO_O_RDWR);
                if (!accepted_handle)
                    co_return -ENOMEM;

                const auto installed = current->allocate_descriptor(accepted_handle);
                if (!installed)
                    co_return -EMFILE;

                accepted.fd = installed.value.value;
            }

            if (accepted.fd < 0)
                co_return static_cast<i32>(accepted.fd);

            if (address &&
                !memory::copy_out_for(current, address.value.bytes(), &accepted.peer))
                co_return -EFAULT;

            rollback.commit();

            if (seal != nullptr)
                seal->store(true, astia::memory_order::release);

            co_return static_cast<i32>(accepted.fd);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor accept_descriptor = accept::descriptor;
} // namespace astia::io::aio::operations
