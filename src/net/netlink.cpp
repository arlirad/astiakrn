#include <astia/api/errno.h>
#include <astia/api/netlink.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/di/context.hpp>
#include <astia/error.hpp>
#include <astia/fs/socket.hpp>
#include <astia/fs/socketer.hpp>
#include <astia/hw/driver.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/share.hpp>
#include <astia/net/address_helper.hpp>
#include <astia/net/control.hpp>
#include <astia/net/link.hpp>
#include <astia/net/netlink.hpp>
#include <astia/net/netlink_abi.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include "../proc/proc.hpp"

namespace astia::net {
    namespace {
        constexpr u32 reply_depth         = 8;
        constexpr u32 reply_capacity      = sizeof(astia_nlmsghdr) + netlink_payload_max;
        constexpr usz subscriber_capacity = 16;

        struct queued_reply {
            u32 length = 0;
            u8  data[reply_capacity]{};
        };

        enum class dump_kind : u8 { none, links, addresses, routes, family };

        constexpr usz handler_capacity = 24;

        // Registration happens at boot or module init; dispatch reads the
        // table under the socket lock.  Entries are values, never instances,
        // so a handler owns no state the registry would have to destroy.
        constinit core::handler_registry<netlink_domain, handler_capacity> handlers;

        constexpr u32 netlink_domain_tag = 0x4E4C; // 'N' 'L'

        extern "C" {
        extern const netlink_descriptor* const __start_astia_netlink_handlers[];
        extern const netlink_descriptor* const __stop_astia_netlink_handlers[];
        }

        bool install_netlink_handler(const void* descriptor, core::owner_id owner) {
            return handlers.install(*static_cast<const netlink_descriptor*>(descriptor),
                                    owner);
        }

        usz count_netlink_handlers(core::owner_id owner) {
            return handlers.count_owner(owner);
        }

        void uninstall_netlink_handlers(core::owner_id owner) {
            (void) handlers.uninstall_owner(owner);
        }

        constinit core::handler_domain netlink_domain_entry{
            netlink_domain_tag, "netlink", &install_netlink_handler,
            &count_netlink_handlers, &uninstall_netlink_handlers};

        void copy_bounded(char (&destination)[ASTIA_NL_IFNAME_MAX], const char* source) {
            u32 index = 0;

            while (index < sizeof(destination) - 1 && source != nullptr &&
                   source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        u8 wire_kind(link_kind kind) {
            switch (kind) {
            case link_kind::ethernet:
                return ASTIA_NL_KIND_ETHERNET;
            case link_kind::loopback:
                return ASTIA_NL_KIND_LOOPBACK;
            case link_kind::point_to_point:
                return ASTIA_NL_KIND_POINT_TO_POINT;
            case link_kind::tunnel:
                return ASTIA_NL_KIND_TUNNEL;
            default:
                return ASTIA_NL_KIND_UNSPECIFIED;
            }
        }

        u16 wire_family(protocol_id protocol) {
            const mm::shptr<address_helper> helper =
                address_helper_for_protocol(protocol);

            return helper ? static_cast<u16>(helper->family())
                          : static_cast<u16>(address_family::unspecified);
        }

        bool wire_protocol(u16 family, u8 length, protocol_id& protocol) {
            const auto helper = address_helper_for(static_cast<address_family>(family));

            if (!helper || length != helper->width())
                return false;

            protocol = helper->protocol();

            return true;
        }

        void fill_link(const netdev& device, u32 index, astia_nl_link& row) {
            row                = {};
            row.index          = index;
            row.flags          = 0;
            row.mtu            = device.mtu();
            row.kind           = wire_kind(device.kind());
            row.address_length = device.address().length;

            if ((device.link_flags() & link_up) != 0)
                row.flags |= ASTIA_NL_LINK_UP;

            if ((device.link_flags() & link_admin_up) != 0)
                row.flags |= ASTIA_NL_LINK_ADMIN_UP;

            copy_bounded(row.name, device.name());

            while (row.name[row.name_length] != '\0') {
                ++row.name_length;
            }

            for (u32 index = 0; index < row.address_length; ++index) {
                row.address[index] = device.address().bytes[index];
            }
        }

        void fill_address(const netdev& device, u32 index,
                          const protocol_address& address, astia_nl_address& row) {
            row        = {};
            row.index  = index;
            row.family = wire_family(address.protocol);
            row.prefix = address.prefix;
            row.length = address.length;

            for (u32 index = 0; index < address.length; ++index) {
                row.bytes[index] = address.bytes[index];
            }

            u8 gateway_length = 0;
            u8 gateway[protocol_address::max_length]{};

            const link* value = device.attached();

            if (value != nullptr &&
                value->gateway(address.protocol, gateway, &gateway_length)) {
                row.gateway_length = gateway_length;

                for (u32 index = 0; index < gateway_length; ++index) {
                    row.gateway[index] = gateway[index];
                }
            }

            copy_bounded(row.name, device.name());
        }

        void fill_route(const net::route& value, astia_nl_route& row) {
            row                    = {};
            row.index              = value.index;
            row.table              = value.table;
            row.metric             = value.metric;
            row.family             = static_cast<u16>(value.destination.family);
            row.destination_length = value.destination_length;
            row.gateway_length     = value.gateway.valid() ? value.gateway.length : 0;
            row.address_length     = value.destination.length;

            if ((value.flags & route_onlink) != 0)
                row.flags |= ASTIA_NL_ROUTE_ONLINK;

            if ((value.flags & route_reject) != 0)
                row.flags |= ASTIA_NL_ROUTE_REJECT;

            if ((value.flags & route_blackhole) != 0)
                row.flags |= ASTIA_NL_ROUTE_BLACKHOLE;

            for (u8 i = 0; i < row.address_length; ++i) {
                row.destination[i] = value.destination.bytes[i];
            }

            for (u8 i = 0; i < row.gateway_length; ++i) {
                row.gateway[i] = value.gateway.bytes[i];
            }

            netdev* device = find_device(value.index);
            if (device != nullptr)
                copy_bounded(row.name, device->name());
        }

        bool wire_route(const astia_nl_route& request, netdev& device, net::route& out) {
            const auto family = static_cast<address_family>(request.family);

            const u8 width = route_address_bytes(family);

            if (width == 0 || request.address_length != width ||
                request.destination_length > static_cast<u8>(width * 8) ||
                (request.gateway_length != 0 && request.gateway_length != width))
                return false;

            const u32 index = di::current().resolve<registry>()->index_of(device);
            if (index == 0)
                return false;

            out             = {};
            out.index       = index;
            out.table       = request.table == 0 ? static_cast<u32>(ASTIA_NL_TABLE_MAIN)
                                                 : request.table;
            out.metric      = request.metric;
            out.destination = address::from_address(family, request.destination,
                                                    request.address_length);
            out.destination_length = request.destination_length;

            if (!out.destination.valid())
                return false;

            if (request.gateway_length != 0) {
                out.gateway = address::from_address(family, request.gateway,
                                                    request.gateway_length);

                if (!out.gateway.valid())
                    return false;
            }

            if ((request.flags & ASTIA_NL_ROUTE_ONLINK) != 0)
                out.flags |= route_onlink;

            if ((request.flags & ASTIA_NL_ROUTE_REJECT) != 0)
                out.flags |= route_reject;

            if ((request.flags & ASTIA_NL_ROUTE_BLACKHOLE) != 0)
                out.flags |= route_blackhole;

            return true;
        }

        u32 write_message(span<u8> out, u16 type, const void* body, u32 body_length,
                          u32 seq) {
            const u32 full = static_cast<u32>(sizeof(astia_nlmsghdr)) + body_length;

            astia_nlmsghdr header{};

            header.length = full;
            header.type   = type;
            header.seq    = seq;

            if (out.size() >= sizeof(header))
                __builtin_memcpy(out.data(), &header, sizeof header);

            if (body != nullptr && body_length != 0 && out.size() > sizeof(header)) {
                const usz capacity = out.size() - sizeof(header);
                const usz moved    = capacity < body_length ? capacity : body_length;

                __builtin_memcpy(out.data() + sizeof(header), body, moved);
            }

            return full;
        }

        class netlink_socket;

        // Sockets that asked for at least one event group.  Entries are raw
        // pointers: the destructor removes itself under the same lock, and a
        // broadcast pins each target with a shared reference (snapshot under
        // the lock) before touching it outside the lock.
        core::spinlock  subscribers_lock;
        netlink_socket* subscribers[subscriber_capacity]{};

        class netlink_socket final : public fs::dgram_sock, public fs::pollable {
            public:
            netlink_socket() = default;

            ~netlink_socket() override {
                arch::interrupt_spinlock_guard guard(subscribers_lock);

                for (netlink_socket*& entry : subscribers) {
                    if (entry == this)
                        entry = nullptr;
                }
            }

            optional<fs::pollable&> as_pollable() override {
                return *this;
            }

            u16 family() const override {
                return static_cast<u16>(address_family::netlink);
            }

            u32 socket_type() const override {
                return SOCK_DGRAM;
            }

            long getsockopt(u32 level, u32 name, span<u8> value, u32& length) override {
                if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO))
                    return -ENOPROTOOPT;

                return fs::socket::getsockopt(level, name, value, length);
            }

            long setsockopt(u32 level, u32 name, span<const u8> value) override {
                if (level == SOL_SOCKET && (name == SO_RCVTIMEO || name == SO_SNDTIMEO))
                    return -ENOPROTOOPT;

                return fs::socket::setsockopt(level, name, value);
            }

            long bind(const astia_sockaddr& address, const char*) override {
                u32 groups = 0;

                if (!netlink_groups(address, groups))
                    return address.family == static_cast<u32>(address_family::netlink)
                               ? -EINVAL
                               : -EAFNOSUPPORT;

                arch::interrupt_spinlock_guard guard(subscribers_lock);

                if (groups == 0) {
                    if (_listed) {
                        for (netlink_socket*& entry : subscribers) {
                            if (entry == this)
                                entry = nullptr;
                        }

                        _listed = false;
                    }
                }
                else if (!_listed) {
                    bool stored = false;

                    for (netlink_socket*& entry : subscribers) {
                        if (entry != nullptr)
                            continue;

                        entry  = this;
                        stored = true;

                        break;
                    }

                    if (!stored)
                        return -ENOSPC;

                    _listed = true;
                }

                _groups = groups;

                return 0;
            }

            long connect(const astia_sockaddr& address, const char*) override {
                return bind(address, nullptr);
            }

            core::task<i64> sendto(span<const u8> data, const astia_sockaddr& destination,
                                   core::cltoken token, bool) override {
                if (token.canceled())
                    co_return -ECANCELED;

                if (destination.family != static_cast<u32>(address_family::netlink))
                    co_return -EAFNOSUPPORT;

                long rc = 0;

                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    rc = handle(data);
                }

                if (rc >= 0)
                    _waiters.wake(POLLIN);

                co_return rc < 0 ? rc : static_cast<i64>(data.size());
            }

            core::task<fs::message> recvfrom(span<u8>      data,
                                             core::cltoken token) override {
                fs::message result{};
                result.source.family = static_cast<u32>(address_family::netlink);
                result.source.len    = 2;

                while (true) {
                    if (token.canceled()) {
                        result.length = -ECANCELED;

                        co_return result;
                    }

                    const u64 generation = _waiters.generation();

                    {
                        arch::interrupt_spinlock_guard guard(_lock);

                        if (_dump != dump_kind::none) {
                            result.length = static_cast<i64>(next_dump(data));

                            co_return result;
                        }

                        if (_count != 0) {
                            queued_reply& entry = _queue[_head];

                            const usz moved =
                                data.size() < entry.length ? data.size() : entry.length;

                            for (usz index = 0; index < moved; ++index) {
                                data[index] = entry.data[index];
                            }

                            result.length = static_cast<i64>(entry.length);

                            _head  = (_head + 1) % reply_depth;
                            _count = _count - 1;

                            co_return result;
                        }
                    }

                    const auto woken = co_await _waiters.wait(POLLIN, generation, token);
                    if (!woken) {
                        result.length = -error_errno(woken.error);

                        co_return result;
                    }
                }
            }

            core::task<i64> sendmsg(span<const u8>                     data,
                                    const astia_sockaddr*              destination,
                                    const mm::shptr<fs::unix_control>& control,
                                    const fs::ip_pktinfo&, core::cltoken token,
                                    bool nonblock) override {
                if (control)
                    co_return -EOPNOTSUPP;

                astia_sockaddr kernel{};
                kernel.family = static_cast<u32>(address_family::netlink);

                const auto sent =
                    co_await sendto(data, destination != nullptr ? *destination : kernel,
                                    token, nonblock);

                co_return sent ? sent.value : error_errno(sent.error);
            }

            core::task<fs::message> recvmsg(span<u8> data, core::cltoken token) override {
                const auto received = co_await recvfrom(data, token);

                if (!received)
                    co_return fs::message{error_errno(received.error), {}, {}, 0};

                co_return received.value;
            }

            u32 poll(u32 events, u32) override {
                u32 ready = 0;

                if ((events & POLLOUT) != 0)
                    ready |= POLLOUT;

                if ((events & POLLIN) != 0) {
                    arch::interrupt_spinlock_guard guard(_lock);

                    if (_count != 0 || _dump != dump_kind::none)
                        ready |= POLLIN;
                }

                return ready;
            }

            /// Append one kernel-pushed message.  The caller pins this
            /// socket with a shared reference, which keeps it alive.
            bool enqueue(const queued_reply& value) {
                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    if (_count == reply_depth)
                        return false;

                    _queue[_tail] = value;
                    _tail         = (_tail + 1) % reply_depth;
                    _count        = _count + 1;
                }

                _waiters.wake(POLLIN);

                return true;
            }

            /// Subscription mask.  Guarded by subscribers_lock.
            u32 groups() const {
                return _groups;
            }

            private:
            long handle(span<const u8> payload) {
                if (payload.size() < sizeof(astia_nlmsghdr))
                    return -EINVAL;

                astia_nlmsghdr header{};

                __builtin_memcpy(&header, payload.data(), sizeof header);

                if (header.length < sizeof(header) || header.length > payload.size())
                    return -EINVAL;

                const usz body_length = header.length - sizeof(header);

                const span<const u8> body(payload.data() + sizeof(header), body_length);

                if (const auto found = handlers.find(header.type); found) {
                    const netlink_entry& entry = found.value->entry;

                    if (entry.kind == message_kind::dump) {
                        if (body_length > netlink_entry::dump_request_max)
                            return queue_error(header.seq, -EINVAL, header.length);

                        _dump                = dump_kind::family;
                        _dump_entry          = entry;
                        _dump_type           = header.type;
                        _dump_index          = 0;
                        _dump_seq            = header.seq;
                        _dump_request_length = body_length;

                        for (usz index = 0; index < body_length; ++index) {
                            _dump_request[index] = body[index];
                        }

                        return 0;
                    }

                    if (entry.kind == message_kind::request) {
                        const i32 result = entry.mutate(body);

                        return queue_error(header.seq, result, header.length);
                    }

                    return queue_error(header.seq, -EOPNOTSUPP, header.length);
                }

                switch (header.type) {
                case ASTIA_NL_GETLINK:
                    _dump        = dump_kind::links;
                    _dump_device = 0;
                    _dump_seq    = header.seq;

                    return 0;
                case ASTIA_NL_GETADDR:
                    _dump         = dump_kind::addresses;
                    _dump_device  = 0;
                    _dump_address = 0;
                    _dump_seq     = header.seq;

                    return 0;
                case ASTIA_NL_GETROUTE:
                    _dump       = dump_kind::routes;
                    _dump_route = 0;
                    _dump_seq   = header.seq;

                    return 0;
                case ASTIA_NL_SETLINK:
                case ASTIA_NL_SETADDR:
                case ASTIA_NL_DELADDR:
                case ASTIA_NL_SETGATEWAY:
                case ASTIA_NL_DELGATEWAY:
                case ASTIA_NL_SETROUTE:
                case ASTIA_NL_DELROUTE:
                    return mutate(header.type, header.seq, body, header.length);
                default:
                    return queue_error(header.seq, -EOPNOTSUPP, header.length);
                }
            }

            long mutate(u16 type, u32 seq, span<const u8> body, u32 original_length) {
                proc::process* current = proc::current_process();

                if (current == nullptr || current->euid() != 0)
                    return queue_error(seq, -EPERM, original_length);

                long rc = -EINVAL;

                if (type == ASTIA_NL_SETROUTE || type == ASTIA_NL_DELROUTE) {
                    if (body.size() != sizeof(astia_nl_route))
                        return queue_error(seq, -EINVAL, original_length);

                    astia_nl_route request{};

                    __builtin_memcpy(&request, body.data(), sizeof request);

                    netdev* device = resolve(request);
                    if (device == nullptr)
                        return queue_error(seq, -ENODEV, original_length);

                    net::route value{};

                    if (!wire_route(request, *device, value))
                        return queue_error(seq, -EINVAL, original_length);

                    const bool changed = type == ASTIA_NL_SETROUTE ? add_route(value)
                                                                   : remove_route(value);

                    return queue_error(
                        seq,
                        changed ? 0 : (type == ASTIA_NL_SETROUTE ? -ENOMEM : -ENOENT),
                        original_length);
                }

                if (type == ASTIA_NL_SETLINK) {
                    if (body.size() != sizeof(astia_nl_link))
                        return queue_error(seq, -EINVAL, original_length);

                    astia_nl_link request{};

                    __builtin_memcpy(&request, body.data(), sizeof request);

                    netdev* device = resolve(request);
                    if (device == nullptr)
                        return queue_error(seq, -ENODEV, original_length);

                    if ((request.change & ASTIA_NL_LINK_CHANGE_ADMIN) != 0) {
                        rc = set_admin_up(*device,
                                          (request.flags & ASTIA_NL_LINK_ADMIN_UP) != 0);
                        if (rc < 0)
                            return queue_error(seq, static_cast<i32>(rc),
                                               original_length);
                    }

                    if ((request.change & ASTIA_NL_LINK_CHANGE_MTU) != 0 &&
                        request.mtu != 0) {
                        rc = set_mtu(*device, request.mtu);
                        if (rc < 0)
                            return queue_error(seq, static_cast<i32>(rc),
                                               original_length);
                    }

                    rc = 0;
                }
                else if (type == ASTIA_NL_SETADDR || type == ASTIA_NL_DELADDR ||
                         type == ASTIA_NL_SETGATEWAY || type == ASTIA_NL_DELGATEWAY) {
                    if (body.size() != sizeof(astia_nl_address))
                        return queue_error(seq, -EINVAL, original_length);

                    astia_nl_address request{};

                    __builtin_memcpy(&request, body.data(), sizeof request);

                    netdev* device = resolve(request);
                    if (device == nullptr)
                        return queue_error(seq, -ENODEV, original_length);

                    protocol_id protocol = protocol_id::none;

                    if (!wire_protocol(request.family, request.length, protocol))
                        return queue_error(seq, -EAFNOSUPPORT, original_length);

                    const span<const u8> address(request.bytes, request.length);

                    if (type == ASTIA_NL_SETGATEWAY || type == ASTIA_NL_DELGATEWAY) {
                        link* target = device->attached();
                        if (target == nullptr)
                            return queue_error(seq, -ENODEV, original_length);

                        const bool changed = type == ASTIA_NL_SETGATEWAY
                                                 ? target->set_gateway(protocol, address)
                                                 : target->clear_gateway(protocol);

                        rc = changed ? 0
                                     : (type == ASTIA_NL_SETGATEWAY ? -EINVAL : -ENOENT);
                    }
                    else {
                        rc = type == ASTIA_NL_SETADDR
                                 ? set_address(*device, protocol, address, request.prefix)
                                 : clear_address(*device, protocol, address);
                    }

                    if (rc < 0)
                        return queue_error(seq, static_cast<i32>(rc), original_length);

                    rc = 0;
                }

                return queue_error(seq, static_cast<i32>(rc), original_length);
            }

            u32 next_dump(span<u8> out) {
                if (_dump == dump_kind::links) {
                    const registry::reader view{*di::current().resolve<registry>()};

                    while (_dump_device < view.count()) {
                        const u32 index = _dump_device + 1;

                        netdev* device = view.at(_dump_device++);

                        if (device == nullptr)
                            continue;

                        astia_nl_link row{};

                        fill_link(*device, index, row);

                        return write_message(out, ASTIA_NL_GETLINK, &row, sizeof row,
                                             _dump_seq);
                    }
                }
                else if (_dump == dump_kind::addresses) {
                    const registry::reader view{*di::current().resolve<registry>()};

                    while (_dump_device < view.count()) {
                        netdev* device = view.at(_dump_device);
                        if (device == nullptr) {
                            ++_dump_device;

                            _dump_address = 0;

                            continue;
                        }

                        const link* value = device->attached();

                        if (value == nullptr || _dump_address >= value->address_count()) {
                            ++_dump_device;

                            _dump_address = 0;

                            continue;
                        }

                        const protocol_address* address =
                            value->address_at(_dump_address++);
                        if (address == nullptr)
                            continue;

                        astia_nl_address row{};

                        fill_address(*device, _dump_device + 1, *address, row);

                        return write_message(out, ASTIA_NL_GETADDR, &row, sizeof row,
                                             _dump_seq);
                    }
                }

                else if (_dump == dump_kind::routes) {
                    net::route value{};

                    if (route_at(_dump_route, value)) {
                        ++_dump_route;

                        astia_nl_route row{};

                        fill_route(value, row);

                        return write_message(out, ASTIA_NL_GETROUTE, &row, sizeof row,
                                             _dump_seq);
                    }
                }
                else if (_dump == dump_kind::family && _dump_entry.fill != nullptr) {
                    u8 payload[netlink_payload_max];

                    const i32 length = _dump_entry.fill(
                        _dump_index, span<const u8>(_dump_request, _dump_request_length),
                        span<u8>(payload, sizeof payload));

                    if (length > 0) {
                        ++_dump_index;

                        return write_message(out, _dump_type, payload,
                                             static_cast<u32>(length), _dump_seq);
                    }
                }

                const u32 seq = _dump_seq;

                _dump = dump_kind::none;

                return write_message(out, ASTIA_NLMSG_DONE, nullptr, 0, seq);
            }

            netdev* resolve(const astia_nl_link& request) {
                if (request.index != 0)
                    return find_device(request.index);

                char name[ASTIA_NL_IFNAME_MAX]{};

                copy_bounded(name, request.name);

                return find_device(name);
            }

            netdev* resolve(const astia_nl_route& request) {
                if (request.index != 0)
                    return find_device(request.index);

                char name[ASTIA_NL_IFNAME_MAX]{};

                copy_bounded(name, request.name);

                return find_device(name);
            }

            netdev* resolve(const astia_nl_address& request) {
                if (request.index != 0)
                    return find_device(request.index);

                char name[ASTIA_NL_IFNAME_MAX]{};

                copy_bounded(name, request.name);

                return find_device(name);
            }

            long queue_error(u32 seq, i32 error, u32 original_length) {
                if (_count == reply_depth)
                    return -ENOMEM;

                astia_nlmsgerr body{};

                body.error           = error;
                body.original_length = original_length;

                queued_reply& entry = _queue[_tail];

                entry.length = write_message(span<u8>(entry.data, sizeof entry.data),
                                             ASTIA_NLMSG_ERROR, &body, sizeof body, seq);

                _tail  = (_tail + 1) % reply_depth;
                _count = _count + 1;

                return 0;
            }

            core::spinlock   _lock;
            core::wait_queue _waiters;
            queued_reply     _queue[reply_depth]{};
            u32              _head  = 0;
            u32              _tail  = 0;
            u32              _count = 0;

            dump_kind _dump         = dump_kind::none;
            u32       _dump_device  = 0;
            u32       _dump_address = 0;
            u32       _dump_route   = 0;
            u32       _dump_seq     = 0;

            netlink_entry _dump_entry{};
            u16           _dump_type  = 0;
            usz           _dump_index = 0;
            u8            _dump_request[netlink_entry::dump_request_max]{};
            usz           _dump_request_length = 0;

            u32  _groups = 0; ///< Guarded by subscribers_lock.
            bool _listed = false;
        };

        /// Serialize one kernel event and fan it out to the sockets that
        /// subscribed to its group.  Interrupt-safe: every lock taken here is
        /// an interrupt guard, the subscriber snapshot pins each target, and
        /// enqueue/wake run after subscribers_lock is released.
        bool broadcast_event(u16 type, const void* value) {
            const auto found = handlers.find(type);

            if (!found || found.value->entry.kind != message_kind::event)
                return false;

            u8 payload[netlink_payload_max];

            const usz length =
                found.value->entry.event(value, span<u8>(payload, sizeof payload));

            if (length == 0 || length > sizeof payload)
                return false;

            queued_reply message{};

            message.length = write_message(span<u8>(message.data, sizeof message.data),
                                           type, payload, static_cast<u32>(length), 0);

            const u32 group = u32{1} << (found.value->entry.group % netlink_group_count);

            mm::shptr<fs::file> targets[subscriber_capacity]{};

            usz target_count = 0;

            {
                arch::interrupt_spinlock_guard guard(subscribers_lock);

                for (netlink_socket* socket : subscribers) {
                    if (socket == nullptr || (socket->groups() & group) == 0)
                        continue;

                    if (auto pinned = socket->self_reference())
                        targets[target_count++] = pinned;
                }
            }

            bool delivered = false;

            for (usz index = 0; index < target_count; ++index) {
                auto* socket = static_cast<netlink_socket*>(targets[index].get());

                delivered = socket->enqueue(message) || delivered;
            }

            return delivered;
        }

        class netlink_socketer final : public fs::socketer {
            public:
            u16 family() const override {
                return static_cast<u16>(address_family::netlink);
            }

            u32 type() const override {
                return SOCK_DGRAM;
            }

            core::task<mm::shptr<fs::file>> create(u32, core::cltoken) override {
                auto value = mm::share<netlink_socket>();

                if (!value)
                    co_return error_t::enomem;

                co_return value;
            }
        };

        core::task<void> step_netlink_domain(astia::init::context&) {
            if (!astia::core::register_handler_domain(netlink_domain_entry))
                co_return astia::error_t::eio;

            for (const netlink_descriptor* const* entry = __start_astia_netlink_handlers;
                 entry != __stop_astia_netlink_handlers; ++entry) {
                if (*entry == nullptr || !handlers.install(**entry, core::kernel_owner))
                    co_return astia::error_t::eio;
            }

            co_return astia::error_t::enone;
        }

        core::task<void> step_netlink(astia::init::context&) {
            // Function-local: a namespace-scope netlink_socketer (the
            // register_socketer target must outlive the call) would register
            // its destructor in .init_array, and the x86_64 entry runs no
            // static constructors (astiakrn#419/#1255).
            // First use is single-threaded (boot), and the kernel builds
            // with -fno-threadsafe-statics, so the .bss guard needs no lock.
            static netlink_socketer factory;

            co_return astia::fs::register_socketer(factory) ? astia::error_t::enone
                                                            : astia::error_t::eio;
        }
    } // namespace

    bool broadcast_netlink_event(u16 type, const void* value) {
        return broadcast_event(type, value);
    }

    bool register_netlink_handler(const netlink_descriptor& value) {
        return core::install_handler(netlink_domain_tag, &value,
                                     hw::current_owner().token);
    }

    void unregister_netlink_handler(u16 type) {
        (void) handlers.uninstall(type);
    }
} // namespace astia::net

// The handler domain is a static table: modules may register their message
// types while loading, which happens in the devices phase.
ASTIA_INIT_STEP(memory, netlink_domain, astia::net::step_netlink_domain)
ASTIA_INIT_STEP(subsystems, netlink, astia::net::step_netlink, "fs")
