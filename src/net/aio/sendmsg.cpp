#include <astia/mm/heap.hpp>

#include "../../io/aio/handler.hpp"
#include "common.hpp"
#include "ip_control.hpp"

namespace astia::io::aio::operations {
    struct sendmsg_view : op_view {
        using op_view::op_view;
    };

    struct sendmsg : handler<sendmsg, opcode::sendmsg, sendmsg_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             sendmsg_view                      view,
                                             core::cltoken token) noexcept {
            mm::shptr<fs::open_file> handle = file_for(view.fd());
            if (!handle)
                co_return -EBADF;

            if (view.length() > max_operation_bytes)
                co_return -EINVAL;

            span<u8> data = span<u8>::bytes(view.address(), view.length());

            if (!memory::user_span_ok_for(data))
                co_return -EFAULT;

            const auto header_ptr =
                memory::user_ptr<astia_msghdr>(view.offset()).validate();
            if (!header_ptr)
                co_return -EFAULT;

            astia_msghdr header{};

            if (!memory::copy_in(&header, header_ptr.value.bytes()))
                co_return -EFAULT;

            auto* dgram  = dgram_for(handle);
            auto* stream = stream_for(handle);

            if (dgram == nullptr && stream == nullptr)
                co_return -EOPNOTSUPP;

            const u64 destination = msghdr_destination(header);

            astia_sockaddr destination_address{};

            if (destination != 0) {
                const auto name =
                    memory::user_ptr<astia_sockaddr>(destination).validate();
                if (!name)
                    co_return -EFAULT;

                if (!memory::copy_in(&destination_address, name.value.bytes()))
                    co_return -EFAULT;

                if (destination_address.family == AF_UNIX) {
                    char socket_path[fs::path_max]{};
                    long path_rc = resolve_unix_path(destination_address, socket_path,
                                                     sizeof socket_path);
                    if (path_rc < 0)
                        co_return static_cast<i32>(path_rc);

                    auto* current = proc::current_process();
                    if (current == nullptr)
                        co_return -ESRCH;

                    if (!socket_node_writable(current, socket_path))
                        co_return -EACCES;
                }
            }

            mm::shptr<fs::unix_control> control{};
            fs::ip_pktinfo              ip{};

            if (header.controllen != 0) {
                if (header.control == nullptr ||
                    header.controllen > fs::unix_control_max_bytes)
                    co_return -EINVAL;

                span<u8> user_control =
                    span<u8>(static_cast<u8*>(header.control), header.controllen);

                if (!memory::user_span_ok_for(user_control))
                    co_return -EFAULT;

                u8 control_bytes[fs::unix_control_max_bytes]{};

                if (!memory::copy_in(control_bytes, user_control))
                    co_return -EFAULT;

                const u16 family = dgram != nullptr ? dgram->family() : stream->family();

                const span<const u8> bytes(control_bytes, header.controllen);

                long parsed = -EOPNOTSUPP;

                if (family == AF_UNIX) {
                    auto* current = proc::current_process();
                    if (!current)
                        co_return -ESRCH;

                    parsed = fs::parse_unix_control(*current, bytes, control);
                }
                else if (family == AF_INET) {
                    parsed = fs::parse_ip_control(bytes, ip);
                }

                if (parsed < 0)
                    co_return static_cast<i32>(parsed);
            }

            if (view.length() == 0 && dgram == nullptr)
                co_return control ? -EOPNOTSUPP : 0;

            auto storage = mm::heap::alloc(view.length() == 0 ? 1 : view.length());
            if (!storage)
                co_return -ENOMEM;

            span<u8> kernel(storage.value, view.length());

            if (view.length() != 0 && !memory::copy_in(kernel.data(), data)) {
                mm::heap::free(storage.value);

                co_return -EFAULT;
            }

            optional<i64> result;

            const bool nonblock =
                (handle->flags() &
                 static_cast<u32>(fs::open_file_status_flags::nonblock)) != 0;

            if (dgram)
                result = co_await dgram->sendmsg(
                    kernel, destination != 0 ? &destination_address : nullptr, control,
                    ip, token, nonblock);
            else
                result = co_await stream->sendmsg(kernel, control, token);

            mm::heap::free(storage.value);

            if (!result)
                co_return static_cast<i32>(error_errno(result.error));

            co_return static_cast<i32>(result.value);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor sendmsg_descriptor = sendmsg::descriptor;
} // namespace astia::io::aio::operations
