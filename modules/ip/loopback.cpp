#include "loopback.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/timer.hpp>
#include <astia/di/context.hpp>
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
            // Deep enough for a burst of nested sends made from one drain:
            // a delivered segment can wake a task that writes several more.
            static constexpr u32 queue_depth = 32;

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

                // The guard below masks interrupts, so sample the caller's
                // gate first: it tells whether delivering inline could
                // re-enter a protocol that still holds its lock.  This
                // assumes every lock that makes reinjection unsafe also
                // masks interrupts (TCP's state lock does); a caller holding
                // a plain spinlock with interrupts on could still re-enter.
                const bool can_drain = arch::cpu::check_interrupts();

                bool drain = false;

                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    if (_stopping)
                        co_return error_t::enodev;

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

                        // Delivering inline re-enters the protocols in the
                        // caller's stack.  That is only safe when the caller
                        // holds no interrupt-masking lock (TCP holds its
                        // state lock across send), so otherwise the drain
                        // runs from the timer tick instead.  Arming under
                        // the lock keeps remove_loopback() from racing it.
                        if (can_drain) {
                            drain = true;
                        }
                        else if (!_armed) {
                            if (core::detail::arm_timer_callback(
                                    this, &loopback_link::drain_entry,
                                    core::ticks_to_nanoseconds(1)))
                                _armed = true;
                            else
                                _draining = false;
                        }
                    }
                }

                if (drain)
                    deliver();

                co_return error_t::enone;
            }

            void rx(net::packet_view) override {}

            /// Reopens a link whose drain was stopped by remove_loopback().
            void start() {
                arch::interrupt_spinlock_guard guard(_lock);

                _head     = 0;
                _count    = 0;
                _draining = false;
                _armed    = false;
                _stopping = false;
            }

            /// Detaches the deferred drain for module teardown: no timer
            /// callback stays queued or running once this returns.
            void stop() {
                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    _stopping = true;
                }

                (void) core::detail::quiesce_timer(this);

                arch::interrupt_spinlock_guard guard(_lock);

                _head     = 0;
                _count    = 0;
                _draining = false;
                _armed    = false;
            }

            private:
            static void drain_entry(void* context) {
                auto* self = static_cast<loopback_link*>(context);
                if (self == nullptr)
                    return;

                {
                    arch::interrupt_spinlock_guard guard(self->_lock);

                    self->_armed = false;
                }

                // Runs from the timer tick, so deliver() re-enters the
                // protocols in interrupt context; by then the sender that
                // armed it has unwound and released its lock, and protocols
                // must already accept rx from interrupt context.
                self->deliver();
            }

            /// Hands queued datagrams to the protocol registry.  Nested sends
            /// only enqueue, so one drain never recurses into itself.
            void deliver() {
                while (true) {
                    u32 length = 0;

                    {
                        arch::interrupt_spinlock_guard guard(_lock);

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

                    net::rx(net::protocol_id::ipv4, *this, _local, view);
                }
            }

            net::address   _local{};
            core::spinlock _lock;
            u8             _buffers[queue_depth][net::datagram_capacity]{};
            u8             _drain[net::datagram_capacity]{};
            u32            _lengths[queue_depth]{};
            u32            _head     = 0;
            u32            _count    = 0;
            bool           _draining = false;
            bool           _armed    = false;
            bool           _stopping = false;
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

        // A previous remove_loopback() withdrew the attach generation; the
        // link must be published again before anyone can resolve it.
        if (loopback_impl.identity() == net::no_link_identity &&
            !loopback_impl.reidentify()) {
            loopback_ready = false;

            return false;
        }

        loopback_impl.start();

        const auto value = mm::shptr<net::link>::borrowed(&loopback_impl);

        if (!value || !loopback_device.attach(value)) {
            loopback_ready = false;

            return false;
        }

        const u8 local[4] = {127, 0, 0, 1};

        (void) loopback_impl.assign_address(net::protocol_id::ipv4,
                                            span<const u8>(local, sizeof local), 8);

        if (!di::current().resolve<net::registry>()->register_device(loopback_device)) {
            loopback_device.detach();

            loopback_ready = false;

            return false;
        }

        return true;
    }

    void remove_loopback() {
        if (!loopback_ready)
            return;

        (void) di::current().resolve<net::registry>()->unregister_device(loopback_device);

        loopback_impl.stop();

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

#ifdef ASTIA_HOST_TEST
    u32 loopback_queue_capacity() {
        return loopback_link::queue_depth;
    }
#endif
} // namespace astia::ip
