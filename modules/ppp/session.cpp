#include "session.hpp"

#include <astia/api/errno.h>
#include <astia/crypto/random.hpp>
#include <astia/di/context.hpp>
#include <astia/net/netlink.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>
#include <astia/proc/thread.hpp>

#include "../../src/proc/task_run.hpp"

namespace astia::ppp {
    namespace {
        core::spinlock instance_lock{};
        session*       instance_value = nullptr;

        constexpr u64 tick_nanoseconds = 1000000000;

        void copy_name(char* destination, usz capacity, const char* source) {
            usz index = 0;

            while (index + 1 < capacity && source != nullptr && source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        bool same_name(const char* first, const char* second) {
            for (usz index = 0; index < ASTIA_PPP_IFNAME_MAX; ++index) {
                if (first[index] != second[index])
                    return false;

                if (first[index] == '\0')
                    return true;
            }

            return true;
        }

        u32 host_from_network(u32 value) {
            return ((value & 0x000000ffu) << 24) | ((value & 0x0000ff00u) << 8) |
                   ((value & 0x00ff0000u) >> 8) | ((value & 0xff000000u) >> 24);
        }

        void address_bytes(u32 value, u8* out) {
            const u32 host = host_from_network(value);

            out[0] = static_cast<u8>(host >> 24);
            out[1] = static_cast<u8>(host >> 16);
            out[2] = static_cast<u8>(host >> 8);
            out[3] = static_cast<u8>(host);
        }
    } // namespace

    session& session::instance() {
        core::spinlock_guard guard(instance_lock);

        if (instance_value == nullptr)
            instance_value = new session;

        return *instance_value;
    }

    void session::thread_entry(void* context) {
        auto* self = static_cast<session*>(context);

        (void) proc::run_task(self->run(), false);
    }

    error_t session::transmit(void* context, span<const u8> data) {
        auto* self = static_cast<session*>(context);

        return tty_port::write(&self->_port, data);
    }

    bool session::running() {
        core::spinlock_guard guard(_lock);

        return _running;
    }

    bool session_active() {
        core::spinlock_guard guard(instance_lock);

        if (instance_value == nullptr)
            return false;

        return instance_value->running();
    }

    long session::start(const astia_ppp_up& request) {
        char tty_name[ASTIA_PPP_TTY_MAX]{};

        copy_name(tty_name, sizeof tty_name, request.tty);

        if (tty_name[0] == '\0')
            return -EINVAL;

        // Resolve the device before taking the session lock: the node
        // registry takes its own locks.
        mm::shptr<fs::file>              node{};
        mm::shptr<fs::device_node_lease> lease{};
        fs::device_node_info             info{};

        const long opened = fs::open_device_node(tty_name, node, lease, &info);

        if (opened < 0)
            return opened;

        {
            core::spinlock_guard guard(_lock);

            if (_running || _stopping)
                return -EALREADY;

            _node          = static_cast<mm::shptr<fs::file>&&>(node);
            _lease         = static_cast<mm::shptr<fs::device_node_lease>&&>(lease);
            _local_request = request.local_address;
            _peer_request  = request.peer_address;
            _flags         = request.flags;
            _local_address = request.local_address;
            _peer_address  = 0;
            _primary_dns   = 0;
            _secondary_dns = 0;
            _state         = ASTIA_PPP_STATE_LCP;
            _running       = true;

            copy_name(_tty, sizeof _tty, tty_name);

            _source.reset();
        }

        if (!proc::spawn_thread(&session::thread_entry, this)) {
            core::spinlock_guard guard(_lock);

            _running = false;
            _state   = ASTIA_PPP_STATE_DOWN;
            _node    = {};
            _lease   = {};

            return -EAGAIN;
        }

        return 0;
    }

    long session::stop(const astia_ppp_down& request) {
        core::clsource* cancellation = nullptr;

        {
            core::spinlock_guard guard(_lock);

            if (!_running)
                return -ENODEV;

            if (request.ifname[0] != '\0' && !same_name(request.ifname, _netdev.name()))
                return -ENODEV;

            if (_stopping)
                return 0;

            _stopping    = true;
            cancellation = &_source;
        }

        (void) cancellation->cancel();

        {
            core::spinlock_guard guard(_lock);

            _stopping = false;
        }

        return 0;
    }

    i32 session::status(usz index, span<u8> payload) {
        if (index != 0)
            return 0;

        astia_ppp_status row{};

        {
            core::spinlock_guard guard(_lock);

            if (!_running)
                return 0;

            copy_name(row.ifname, sizeof row.ifname, _netdev.name());
            copy_name(row.tty, sizeof row.tty, _tty);

            row.state         = _state;
            row.local_address = _local_address;
            row.peer_address  = _peer_address;
            row.primary_dns   = _primary_dns;
            row.secondary_dns = _secondary_dns;
        }

        if (payload.size() < sizeof row)
            return -EINVAL;

        __builtin_memcpy(payload.data(), &row, sizeof row);

        return 1;
    }

    void session::publish_state(u32 value) {
        astia_ppp_status row{};

        {
            core::spinlock_guard guard(_lock);

            _state = value;

            if (value == ASTIA_PPP_STATE_DOWN)
                _running = false;

            copy_name(row.ifname, sizeof row.ifname, _netdev.name());
            copy_name(row.tty, sizeof row.tty, _tty);

            row.state         = _state;
            row.local_address = _local_address;
            row.peer_address  = _peer_address;
            row.primary_dns   = _primary_dns;
            row.secondary_dns = _secondary_dns;
        }

        (void) net::broadcast_netlink_event(ASTIA_NL_PPP_EVENT, &row);
    }

    core::task<i64> session::run() {
        const auto attached = co_await _port.attach(_node, _source.token());

        if (!attached || !attached.value) {
            teardown();

            co_return -ENODEV;
        }

        _link.set_transmit(&session::transmit, this);

        _port.bind(_serial);

        lcp::settings settings{};

        settings.mru  = 1500;
        settings.accm = 0;

        _device.link_control().configure(settings);

        u32 magic = 0;

        if (!crypto::random_bytes(&magic, sizeof magic))
            magic = 0x5a5a0001u;

        _device.link_control().set_magic(magic);
        _device.internet_control().set_local_address(_local_request);

        _netdev.set_kind(net::link_kind::point_to_point);
        _netdev.set_mtu(static_cast<u16>(_link.mru()));
        _netdev.add_link_flags(net::link_up | net::link_admin_up);
        (void) _netdev.attach(mm::shptr<net::link>::borrowed(&_link));

        const bool registered =
            di::current().resolve<net::registry>()->register_device(_netdev);

        bool up = false;

        if (registered) {
            const auto result =
                co_await _device.run(_serial, _source.token(), tick_nanoseconds);

            up = result && result.value;
        }

        if (up) {
            const u32 local = _device.local_address();
            const u32 peer  = _device.peer_address();

            {
                core::spinlock_guard guard(_lock);

                _local_address = local;
                _peer_address  = peer;
                _primary_dns   = _device.primary_dns();
                _secondary_dns = _device.secondary_dns();
            }

            const u32 index = di::current().resolve<net::registry>()->index_of(_netdev);

            if (index != 0 && peer != 0) {
                u8 peer_bytes[4]{};

                address_bytes(peer, peer_bytes);

                net::route entry{};

                entry.destination = net::address::from_address(
                    net::address_family::inet, peer_bytes, sizeof peer_bytes);
                entry.destination_length = 32;
                entry.index              = index;
                entry.flags              = net::route_onlink;

                (void) net::add_route(entry);

                if ((_flags & ASTIA_PPP_FLAG_DEFAULT_ROUTE) != 0) {
                    entry         = {};
                    entry.gateway = net::address::from_address(
                        net::address_family::inet, peer_bytes, sizeof peer_bytes);
                    entry.index = index;

                    (void) net::add_route(entry);
                }
            }

            publish_state(ASTIA_PPP_STATE_OPENED);

            // The session stays up until it is stopped: the receive loop
            // ended only for a reason (peer, port or token).
        }

        teardown();

        co_return up ? 0 : -ECANCELED;
    }

    void session::teardown() {
        const u32 index = di::current().resolve<net::registry>()->index_of(_netdev);
        if (index != 0) {
            net::forget_routes(index);

            net::protocol_address current{};

            if (_link.protocol_address_at(net::protocol_id::ipv4, 0, current))
                (void) _link.remove_address(
                    net::protocol_id::ipv4,
                    span<const u8>(current.bytes, current.length));
        }

        _netdev.detach();

        if (index != 0)
            (void) di::current().resolve<net::registry>()->unregister_device(_netdev);

        _port.detach();

        _node  = {};
        _lease = {};

        publish_state(ASTIA_PPP_STATE_DOWN);
    }
} // namespace astia::ppp
