#include <astia/mm/heap.hpp>

#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct recvfrom_view : op_view {
        using op_view::op_view;
    };

    struct recvfrom : handler<recvfrom, opcode::recvfrom, recvfrom_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             recvfrom_view                     view,
                                             core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            mm::shptr<fs::open_file> handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            const auto address =
                memory::user_ptr<astia_sockaddr>(view.offset()).validate_for(current);

            if (!memory::user_span_writable_ok_for(
                    current, span<u8>::bytes(view.address(), view.length())) ||
                !address ||
                !memory::user_span_writable_ok_for(current, address.value.bytes()))
                co_return -EFAULT;

            if (view.length() > max_operation_bytes)
                co_return -EINVAL;

            if (view.length() == 0)
                co_return 0;

            auto* dgram  = dgram_for(handle);
            auto* stream = stream_for(handle);

            if (dgram == nullptr && stream == nullptr)
                co_return -EOPNOTSUPP;

            // Datagram peek would have to hand back the queue head without
            // popping it; until a backend can, refuse instead of consuming
            // data the caller only asked to inspect.
            if (dgram != nullptr && (view.aux() & ASTIA_MSG_PEEK) != 0)
                co_return -EOPNOTSUPP;

            auto storage = mm::heap::alloc(view.length());
            if (!storage)
                co_return -ENOMEM;

            span<u8> kernel(storage.value, view.length());

            optional<fs::message> received;

            if (dgram != nullptr)
                received = co_await dgram->recvfrom(kernel, token);
            else if ((view.aux() & ASTIA_MSG_PEEK) != 0)
                received = co_await stream->peekmsg(kernel, token);
            else
                received = co_await stream->recvmsg(kernel, token);

            if (!received) {
                mm::heap::free(storage.value);

                co_return static_cast<i32>(error_errno(received.error));
            }

            const fs::message message = received.value;

            if (message.length < 0) {
                mm::heap::free(storage.value);

                co_return static_cast<i32>(message.length);
            }

            const datagram_receive resolved =
                resolve_datagram_receive(message, kernel.size(), view.aux());

            if (!memory::copy_out_for(current,
                                      span<u8>::bytes(view.address(), resolved.copied),
                                      storage.value)) {
                mm::heap::free(storage.value);

                co_return -EFAULT;
            }

            mm::heap::free(storage.value);

            astia_sockaddr source{};

            if (dgram != nullptr)
                source = message.source;

            if (!memory::copy_out_for(current, address.value.bytes(), &source))
                co_return -EFAULT;

            co_return resolved.reported;
        }
    };

    extern const operation_descriptor recvfrom_descriptor = recvfrom::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(recvfrom);
} // namespace astia::io::aio::operations
