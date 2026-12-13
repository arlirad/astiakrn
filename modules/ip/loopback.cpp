#include "loopback.hpp"

#include <astia/core/spinlock.hpp>
#include <astia/net/netdev.hpp>
#include <astia/net/protocol.hpp>
#include <astia/net/registry.hpp>

namespace astia::ip {
    namespace {
        /// IPv4 loopback: a queue of datagrams re-injected through the
        /// protocol registry.  The drain loop is iterative, so a local
        /// request/response pair does not grow the stack.
        class loopback_link final : public net::link {
            public:
            static constexpr u32 queue_depth = 4;

            loopback_link() {
                u8 zero[6]{};

                _local = net::address::from_packet(zero, sizeof zero);
            }

            net::link_kind kind() const override {
                return net::link_kind::loopback;
            }

            net::hardware_type hardware() const override {
                return net::hardware_type::unspecified;
            }

            const net::address& local_address() const override {
                return _local;
            }

            net::mtu maximum_transfer_unit() const override {
                return net::mtu{net::datagram_capacity};
            }

            core::task<void> send(const net::address&, net::protocol_id protocol,
                                  span<const u8> payload, core::cltoken token) override {
                if (token.canceled())
                    co_return error_t::ecanceled;

                if (protocol != net::protocol_id::ipv4)
                    co_return error_t::enosys;

                if (payload.size() > net::datagram_capacity)
                    co_return error_t::e2big;

                bool drain = false;

                {
                    core::spinlock_guard guard(_lock);

                    if (_count == queue_depth)
                        co_return error_t::eagain;

                    const u32 slot = (_head + _count) % queue_depth;

                    for (usz index = 0; index < payload.size(); ++index) {
                        _buffers[slot][index] = payload.data()[index];
                    }

                    _lengths[slot] = static_cast<u32>(payload.size());

                    ++_count;

                    if (!_draining) {
                        _draining = true;
                        drain     = true;
                    }
                }

                if (!drain)
                    co_return error_t::enone;

                while (true) {
                    u32 length = 0;

                    {
                        core::spinlock_guard guard(_lock);

                        if (_count == 0) {
                            _draining = false;

                            break;
                        }

                        length = _lengths[_head];

                        for (u32 index = 0; index < length; ++index) {
                            _drain[index] = _buffers[_head][index];
                        }

                        _head = (_head + 1) % queue_depth;

                        --_count;
                    }

                    net::packet_view view{};

                    view.first  = span<const u8>(_drain, length);
                    view.length = length;

                    net::rx(net::protocol_id::ipv4, *this, net::address{}, view);
                }

                co_return error_t::enone;
            }

            void rx(net::packet_view) override {}

            private:
            net::address   _local{};
            core::spinlock _lock;
            u8             _buffers[queue_depth][net::datagram_capacity]{};
            u8             _drain[net::datagram_capacity]{};
            u32            _lengths[queue_depth]{};
            u32            _head     = 0;
            u32            _count    = 0;
            bool           _draining = false;
        };

        net::netdev   loopback_device{"lo"};
        loopback_link loopback_impl;
        bool          loopback_ready = false;
    } // namespace

    bool ensure_loopback() {
        if (loopback_ready)
            return true;

        loopback_ready = true;

        loopback_device.set_kind(net::link_kind::loopback);
        loopback_device.set_mtu(static_cast<u16>(net::datagram_capacity));
        loopback_device.set_link_flags(net::link_up | net::link_admin_up);

        u8 zero[6]{};

        loopback_device.set_mac(zero);

        const auto value = mm::shptr<net::link>::borrowed(&loopback_impl);

        if (!value || !loopback_device.attach(value)) {
            loopback_ready = false;

            return false;
        }

        const u8 local[4] = {127, 0, 0, 1};

        (void) loopback_impl.assign_address(net::protocol_id::ipv4,
                                            span<const u8>(local, sizeof local), 8);

        if (!net::devices().register_device(loopback_device)) {
            loopback_device.detach();

            loopback_ready = false;

            return false;
        }

        return true;
    }

    void remove_loopback() {
        if (!loopback_ready)
            return;

        (void) net::devices().unregister_device(loopback_device);

        loopback_device.detach();

        const u8 local[4] = {127, 0, 0, 1};

        (void) loopback_impl.remove_address(net::protocol_id::ipv4,
                                            span<const u8>(local, sizeof local));

        loopback_impl.invalidate_identity();

        loopback_ready = false;
    }

    net::link* loopback_link() {
        return loopback_device.attached();
    }
} // namespace astia::ip
