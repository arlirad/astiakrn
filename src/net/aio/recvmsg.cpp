#include <astia/mm/heap.hpp>

#include "../../io/aio/handler.hpp"
#include "common.hpp"
#include "ip_control.hpp"

namespace astia::io::aio::operations {
    namespace {
        class descriptor_rollback final {
            public:
            explicit descriptor_rollback(proc::process& receiver) : _receiver(receiver) {}

            ~descriptor_rollback() {
                if (!_committed)
                    fs::rollback_unix_control(_receiver, _installation);
            }

            descriptor_rollback(const descriptor_rollback&)            = delete;
            descriptor_rollback& operator=(const descriptor_rollback&) = delete;

            fs::unix_control_installation& installation() {
                return _installation;
            }

            void commit() {
                _committed = true;
            }

            private:
            proc::process&                _receiver;
            fs::unix_control_installation _installation{};
            bool                          _committed = false;
        };
    } // namespace

    struct recvmsg_view : op_view {
        using op_view::op_view;
    };

    struct recvmsg : handler<recvmsg, opcode::recvmsg, recvmsg_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             recvmsg_view                      view,
                                             core::cltoken token) noexcept {
            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            mm::shptr<fs::open_file> handle = file_for(current, view.fd());
            if (!handle)
                co_return -EBADF;

            if (view.length() > max_operation_bytes)
                co_return -EINVAL;

            descriptor_rollback rollback(*current);

            span<u8> data = span<u8>::bytes(view.address(), view.length());

            if (!memory::user_span_writable_ok_for(current, data))
                co_return -EFAULT;

            const auto header_ptr =
                memory::user_ptr<astia_msghdr>(view.offset()).validate_for(current);
            if (!header_ptr)
                co_return -EFAULT;

            astia_msghdr header{};

            if (!memory::copy_in(current, &header, header_ptr.value.bytes()))
                co_return -EFAULT;

            if (header.controllen != 0) {
                u32 capacity = header.controllen;

                if (capacity > fs::unix_control_max_bytes)
                    capacity = fs::unix_control_max_bytes;

                if (header.control == nullptr ||
                    !memory::user_span_writable_ok_for(
                        current, span<u8>(static_cast<u8*>(header.control), capacity)))
                    co_return -EFAULT;
            }

            const u64 source = msghdr_destination(header);

            optional<memory::validated_user_ptr<astia_sockaddr>> source_ptr;

            if (source != 0) {
                source_ptr =
                    memory::user_ptr<astia_sockaddr>(source).validate_for(current);

                if (!source_ptr ||
                    !memory::user_span_writable_ok_for(current, source_ptr.value.bytes()))
                    co_return -EFAULT;
            }

            auto* dgram  = dgram_for(handle);
            auto* stream = stream_for(handle);

            if (dgram == nullptr && stream == nullptr)
                co_return -EOPNOTSUPP;

            if (view.length() == 0 && dgram == nullptr)
                co_return header.controllen != 0 ? -EOPNOTSUPP : 0;

            if (dgram != nullptr && (header.flags & ASTIA_MSG_PEEK) != 0)
                co_return -EOPNOTSUPP;

            auto storage = mm::heap::alloc(view.length() == 0 ? 1 : view.length());
            if (!storage)
                co_return -ENOMEM;

            span<u8> kernel(storage.value, view.length());

            optional<fs::message> received;

            if (dgram)
                received = co_await dgram->recvmsg(kernel, token);
            else if ((header.flags & ASTIA_MSG_PEEK) != 0)
                received = co_await stream->peekmsg(kernel, token);
            else
                received = co_await stream->recvmsg(kernel, token);

            if (!received) {
                mm::heap::free(storage.value);

                co_return static_cast<i32>(error_errno(received.error));
            }

            fs::message message = received.value;

            if (message.length < 0) {
                mm::heap::free(storage.value);

                co_return static_cast<i32>(message.length);
            }

            const datagram_receive resolved =
                resolve_datagram_receive(message, kernel.size(), header.flags);

            if (!memory::copy_out_for(current, span<u8>(data.data(), resolved.copied),
                                      storage.value)) {
                mm::heap::free(storage.value);

                co_return -EFAULT;
            }

            mm::heap::free(storage.value);

            u8  control[fs::unix_control_max_bytes]{};
            u32 control_used  = 0;
            u32 message_flags = 0;

            if (message.control && header.controllen != 0) {
                u32 capacity = header.controllen;

                if (capacity > fs::unix_control_max_bytes)
                    capacity = fs::unix_control_max_bytes;

                const long built = fs::build_unix_control(
                    *current, *message.control, header.flags, span<u8>(control, capacity),
                    control_used, message_flags, rollback.installation());
                if (built < 0)
                    co_return static_cast<i32>(built);

                if (control_used != 0 &&
                    !memory::copy_out_for(
                        current, span<u8>(static_cast<u8*>(header.control), control_used),
                        control))
                    co_return -EFAULT;
            }

            if (message.has_pktinfo) {
                u32 capacity = header.controllen;

                if (capacity > fs::unix_control_max_bytes)
                    capacity = fs::unix_control_max_bytes;

                bool truncated = false;

                const u32 written = fs::append_ip_pktinfo(
                    span<u8>(control + control_used, capacity - control_used),
                    message.pktinfo, truncated);

                if (truncated)
                    message_flags |= ASTIA_MSG_CTRUNC;

                control_used += written;

                if (written != 0 &&
                    !memory::copy_out_for(
                        current, span<u8>(static_cast<u8*>(header.control), control_used),
                        control))
                    co_return -EFAULT;
            }

            if (source_ptr &&
                !memory::copy_out_for(current, source_ptr.value.bytes(), &message.source))
                co_return -EFAULT;

            header.controllen = control_used;
            header.msg_flags  = message_flags | resolved.msg_flags;

            if (!memory::copy_out_for(current, header_ptr.value.bytes(), &header))
                co_return -EFAULT;

            rollback.commit();

            co_return resolved.reported;
        }
    };

    extern const operation_descriptor recvmsg_descriptor = recvmsg::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(recvmsg);
} // namespace astia::io::aio::operations
