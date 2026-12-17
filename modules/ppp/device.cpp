#include "device.hpp"

#include <astia/core/timeout.hpp>
#include <astia/net/protocol.hpp>

namespace astia::ppp {
    device::device(link& value) : _link(value), _lcp(*this), _ipcp(*this) {
        _link.set_control(&device::on_control, this);
    }

    void device::on_control(void* context, u16 protocol, span<const u8> information) {
        static_cast<device*>(context)->receive(protocol, information);
    }

    void device::push(u16 protocol, span<const u8> packet) {
        if (_count == queue_depth) {
            // Drop the oldest: a control peer retransmits.
            _head = (_head + 1) % queue_depth;

            --_count;
        }

        queued_packet& slot = _queue[(_head + _count) % queue_depth];

        slot.protocol = protocol;
        slot.length   = static_cast<u16>(
            packet.size() < sizeof slot.data ? packet.size() : sizeof slot.data);

        for (usz index = 0; index < slot.length; ++index) {
            slot.data[index] = packet.data()[index];
        }

        ++_count;
    }

    bool device::pop(queued_packet& out) {
        if (_count == 0)
            return false;

        out = _queue[_head];

        _head = (_head + 1) % queue_depth;

        --_count;

        return true;
    }

    void device::receive(u16 protocol, span<const u8> packet) {
        push(protocol, packet);

        _waiters.wake(event_control);
    }

    void device::tick() {
        if (_lcp.opened()) {
            if (_ipcp_started)
                (void) _ipcp.tick();
        }
        else {
            (void) _lcp.tick();
        }

        _waiters.wake(event_control);
    }

    void device::shutdown() {
        _lcp.stop();

        if (_ipcp_started)
            _ipcp.stop();

        _waiters.wake(event_control);
    }

    device::progress device::step(bool timeout) {
        queued_packet event{};

        while (pop(event)) {
            const span<const u8> packet(event.data, event.length);

            if (event.protocol == protocol_lcp)
                _lcp.receive(packet);
            else if (event.protocol == protocol_ipcp)
                _ipcp.receive(packet);
        }

        if (_lcp.current() == negotiator::state::closed ||
            (_ipcp_started && _ipcp.current() == negotiator::state::closed))
            return progress::failed;

        if (_lcp.opened() && _ipcp.opened())
            return progress::opened;

        if (_lcp.opened() && !_ipcp_started) {
            _ipcp_started = true;

            // The peer's options now shape what we send and accept.
            _link.set_mru(_lcp.peer_mru());
            _link.set_send_accm(_lcp.peer_accm());
            _link.set_receive_accm(_lcp.local_accm());

            _ipcp.start();
        }

        if (timeout)
            tick();

        return progress::waiting;
    }

    void device::publish_address() {
        const u32 address = _ipcp.local_address();
        if (address == 0)
            return;

        const u8 bytes[4] = {static_cast<u8>(address >> 24),
                             static_cast<u8>(address >> 16),
                             static_cast<u8>(address >> 8), static_cast<u8>(address)};

        _link.assign_address(net::protocol_id::ipv4, span<const u8>(bytes, 4), 32);
    }

    core::task<bool> device::bring_up(core::cltoken token) {
        if (token.canceled())
            co_return false;

        _lcp.start();

        while (true) {
            const progress state = step(false);

            if (state == progress::opened)
                break;

            if (state == progress::failed)
                co_return false;

            const u64 generation = _waiters.generation();

            if (_count != 0)
                continue;

            const auto waited = co_await _waiters.wait(event_control, generation, token);
            if (!waited)
                co_return false;
        }

        publish_address();

        co_return true;
    }

    core::task<bool> device::run(serial& port, core::cltoken token,
                                 u64 tick_nanoseconds) {
        if (token.canceled())
            co_return false;

        _lcp.start();

        while (true) {
            u8 buffer[128]{};

            core::timeout_source timeout(token, tick_nanoseconds);

            const auto received =
                co_await port.read(span<u8>(buffer, sizeof buffer), timeout.token());

            if (!received)
                co_return false;

            if (received.value > 0) {
                net::packet_view view{};

                view.first  = span<const u8>(buffer, static_cast<u32>(received.value));
                view.length = static_cast<u32>(received.value);

                _link.rx(view);
            }
            else if (received.value == 0 ||
                     (received.value < 0 && received.value != -EAGAIN)) {
                co_return false;
            }

            const progress state = step(timeout.expired());

            (void) co_await port.flush(token);

            if (state == progress::opened)
                break;

            if (state == progress::failed)
                co_return false;

            if (token.canceled())
                co_return false;
        }

        publish_address();

        co_return true;
    }

    void device::control_transmit(u16 protocol, span<const u8> packet) {
        (void) _link.transmit(protocol, packet);
    }

    void device::control_opened(u16 protocol) {
        if (protocol == protocol_ipcp)
            _waiters.wake(event_control);
    }

    void device::control_closed(u16 protocol) {
        (void) protocol;

        _waiters.wake(event_control);
    }
} // namespace astia::ppp
