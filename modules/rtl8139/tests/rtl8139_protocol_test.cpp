#include "../rtl8139_protocol.hpp"
#include "../rtl8139_teardown.hpp"

#include <cassert>
#include <cstdint>

using namespace astia::rtl8139;

namespace {
    struct fake_irq {
        bool      registered        = false;
        bool      refuse_unregister = false;
        int       mask_calls        = 0;
        int       unregister_calls  = 0;
        int       report_calls      = 0;
        astia::u8 reported_line     = 0xff;
    };

    fake_irq irq_state;

    bool fake_unregister(astia::u8) {
        ++irq_state.unregister_calls;

        if (irq_state.refuse_unregister)
            return false;

        irq_state.registered = false;

        return true;
    }

    bool fake_mask(astia::u8) {
        ++irq_state.mask_calls;

        return true;
    }

    void fake_report(astia::u8 line) {
        ++irq_state.report_calls;

        irq_state.reported_line = line;
    }

    const intx_ops fake_ops{&fake_unregister, &fake_mask, &fake_report};

    void write_ring(uint8_t* ring, uint16_t offset, const uint8_t* data,
                    uint16_t length) {
        for (uint16_t index = 0; index < length; ++index) {
            ring[(static_cast<uint32_t>(offset) + index) & (rx_ring_size - 1u)] =
                data[index];
        }
    }

    void write_header(uint8_t* ring, uint16_t offset, uint16_t status,
                      uint16_t wire_length) {
        const uint8_t header[] = {
            static_cast<uint8_t>(status), static_cast<uint8_t>(status >> 8),
            static_cast<uint8_t>(wire_length), static_cast<uint8_t>(wire_length >> 8)};

        write_ring(ring, offset, header, sizeof header);
    }

    void reclaim(void*, const tx_request*, int) {}

    void test_rx_ownership() {
        uint8_t storage[rx_ring_allocation]{};
        rx_ring ring;

        ring.reset(storage, static_cast<uint16_t>(rx_ring_size - 5));

        const uint8_t header[]  = {static_cast<uint8_t>(rx_status_ok), 0, 12, 0};
        const uint8_t payload[] = {1, 2, 3, 4, 5, 6, 7, 8};
        const uint8_t crc[]     = {9, 10, 11, 12};

        write_ring(storage, ring.cursor(), header, sizeof header);
        write_ring(storage, static_cast<uint16_t>(ring.cursor() + sizeof header), payload,
                   sizeof payload);
        write_ring(storage,
                   static_cast<uint16_t>(ring.cursor() + sizeof header + sizeof payload),
                   crc, sizeof crc);

        rx_packet packet{};

        assert(ring.acquire(packet) == rx_inspect_result::ready);
        assert(packet.view.segment_count() == 2);
        assert(ring.recycle(packet));
        assert(!ring.recycle(packet));
    }

    void test_tx_ownership() {
        const uint8_t payload[] = {1, 2, 3, 4};
        tx_request    request{};

        request.data     = payload;
        request.physical = 0x1000;
        request.length   = sizeof payload;
        request.reclaim  = reclaim;

        tx_ring ring;

        ring.initialize();
        assert(ring.available() == 0);
        assert(ring.claim(0, request));
        assert(!ring.claim(0, request));
        assert(ring.state(0) == tx_slot_state::device);

        tx_request completed{};

        assert(ring.complete(0, completed));
        assert(completed.data == request.data);
        assert(ring.state(0) == tx_slot_state::completion);
        assert(ring.restore(0));
        assert(ring.state(0) == tx_slot_state::device);
        assert(ring.release(0));
        assert(ring.state(0) == tx_slot_state::free);
    }

    void test_intx_teardown_refusal_is_sticky() {
        irq_state = {};

        intx_claim claim;

        assert(claim.claim(11));
        assert(claim.active());
        assert(claim.line() == 11);

        irq_state.registered        = true;
        irq_state.refuse_unregister = true;

        assert(!claim.release(fake_ops));
        assert(claim.active());
        assert(claim.line() == 11);
        assert(irq_state.registered);
        assert(irq_state.mask_calls == 1);
        assert(irq_state.unregister_calls == 1);
        assert(irq_state.report_calls == 1);
        assert(irq_state.reported_line == 11);

        assert(!claim.release(fake_ops));
        assert(claim.active());
        assert(irq_state.registered);
        assert(irq_state.mask_calls == 2);
        assert(irq_state.unregister_calls == 2);
        assert(irq_state.report_calls == 2);

        irq_state.refuse_unregister = false;

        assert(claim.release(fake_ops));
        assert(!claim.active());
        assert(claim.line() == 0);
        assert(!irq_state.registered);
        assert(irq_state.unregister_calls == 3);

        assert(claim.release(fake_ops));
        assert(irq_state.unregister_calls == 3);
    }

    void test_intx_claim_rejects_invalid_line() {
        irq_state = {};

        intx_claim claim;

        assert(!claim.claim(16));
        assert(!claim.active());
        assert(claim.release(fake_ops));
        assert(irq_state.unregister_calls == 0);
    }

    void test_malformed_invalid_length_is_dropped_and_advanced() {
        const uint32_t lengths[] = {0, 3, rx_ring_size, rx_ring_size + 1, 0xffffu};

        for (uint32_t length : lengths) {
            uint8_t        storage[rx_ring_allocation]{};
            rx_ring        ring;
            const uint16_t hardware_cursor = 64;

            ring.reset(storage, 0);
            write_header(storage, 0, rx_status_ok, static_cast<uint16_t>(length));

            unsigned       deliveries = 0;
            unsigned       drops      = 0;
            const unsigned serviced   = drain_rx(
                ring, hardware_cursor, rx_drain_limit,
                [&deliveries](const rx_packet&) { ++deliveries; },
                [&drops](uint16_t cursor, bool dropped) {
                    assert(dropped);
                    assert(cursor == hardware_cursor);

                    ++drops;
                });

            assert(serviced == 1);
            assert(drops == 1);
            assert(deliveries == 0);
            assert(ring.cursor() == hardware_cursor);
            assert(!ring.pending(hardware_cursor));
        }
    }

    void test_malformed_status_skips_to_aligned_next() {
        const uint16_t statuses[] = {
            0,
            static_cast<uint16_t>(rx_status_ok | rx_status_frame_alignment),
        };

        for (uint16_t status : statuses) {
            uint8_t        storage[rx_ring_allocation]{};
            rx_ring        ring;
            const uint16_t malformed_cursor = 32;
            const uint16_t valid_cursor     = 48;
            const uint16_t hardware_cursor  = 64;
            const uint8_t  payload[]        = {1, 2, 3, 4, 5, 6, 7, 8};
            const uint8_t  crc[]            = {9, 10, 11, 12};

            ring.reset(storage, malformed_cursor);
            write_header(storage, malformed_cursor, status, 12);
            write_header(storage, valid_cursor, rx_status_ok, 12);
            write_ring(storage, static_cast<uint16_t>(valid_cursor + rx_header_size),
                       payload, sizeof payload);
            write_ring(
                storage,
                static_cast<uint16_t>(valid_cursor + rx_header_size + sizeof payload),
                crc, sizeof crc);

            unsigned       deliveries = 0;
            unsigned       drops      = 0;
            const unsigned serviced   = drain_rx(
                ring, hardware_cursor, rx_drain_limit,
                [&deliveries, &payload, &storage](const rx_packet& packet) {
                    assert(packet.view.ring_offset == valid_cursor);
                    assert(packet.view.length == sizeof payload);
                    assert(packet.view.first.data ==
                             storage + valid_cursor + rx_header_size);

                    for (uint16_t index = 0; index < sizeof payload; ++index) {
                        assert(packet.view.first.data[index] == payload[index]);
                    }

                    ++deliveries;
                },
                [&drops](uint16_t cursor, bool dropped) {
                    if (dropped) {
                        assert(cursor == valid_cursor);

                        ++drops;
                    }
                });

            assert(serviced == 2);
            assert(drops == 1);
            assert(deliveries == 1);
            assert(ring.cursor() == hardware_cursor);
        }
    }

    void test_malformed_skip_spanning_wrap_preserves_following_packet() {
        uint8_t        storage[rx_ring_allocation]{};
        rx_ring        ring;
        const uint16_t malformed_cursor  = static_cast<uint16_t>(rx_ring_size - 8);
        const uint16_t valid_cursor      = 8;
        const uint16_t hardware_cursor   = 20;
        const uint8_t  wrapped_payload[] = {0x10, 0x11, 0x12, 0x13,
                                            0x14, 0x15, 0x16, 0x17};
        const uint8_t  valid_payload[]   = {0x20, 0x21, 0x22, 0x23};
        const uint8_t  crc[]             = {9, 10, 11, 12};

        ring.reset(storage, malformed_cursor);
        write_header(storage, malformed_cursor, 0, 12);
        write_ring(storage, static_cast<uint16_t>(malformed_cursor + rx_header_size),
                   wrapped_payload, sizeof wrapped_payload);
        write_header(storage, valid_cursor, rx_status_ok, 8);
        write_ring(storage, static_cast<uint16_t>(valid_cursor + rx_header_size),
                   valid_payload, sizeof valid_payload);
        write_ring(
            storage,
            static_cast<uint16_t>(valid_cursor + rx_header_size + sizeof valid_payload),
            crc, sizeof crc);

        unsigned       deliveries = 0;
        unsigned       drops      = 0;
        const unsigned serviced   = drain_rx(
            ring, hardware_cursor, rx_drain_limit,
            [&deliveries, &valid_payload](const rx_packet& packet) {
                assert(packet.view.length == sizeof valid_payload);

                for (uint16_t index = 0; index < sizeof valid_payload; ++index) {
                    assert(packet.view.first.data[index] == valid_payload[index]);
                }

                ++deliveries;
            },
            [&drops](uint16_t cursor, bool dropped) {
                if (dropped) {
                    assert(cursor == 8);

                    ++drops;
                }
            });

        assert(serviced == 2);
        assert(drops == 1);
        assert(deliveries == 1);
        assert(ring.cursor() == hardware_cursor);
    }

    void test_malformed_recovery_publishes_capr() {
        uint8_t        storage[rx_ring_allocation]{};
        uint8_t        registers[0x100]{};
        register_file  device_registers(registers, sizeof registers);
        rx_ring        ring;
        const uint16_t hardware_cursor = 64;

        ring.reset(storage, 0);
        write_header(storage, 0, rx_status_ok, 0);

        auto publish = [&device_registers](uint16_t cursor, bool dropped) {
            assert(dropped);
            device_registers.write16(register_offset::current_address,
                                     capr_for_cursor(cursor));
        };

        (void) drain_rx(
            ring, hardware_cursor, rx_drain_limit,
            [](const rx_packet&) { assert(false); }, publish);

        assert(ring.cursor() == hardware_cursor);
        assert(device_registers.read16(register_offset::current_address) ==
               capr_for_cursor(hardware_cursor));
    }

    void test_malformed_without_hardware_progress_advances_header() {
        uint8_t storage[rx_ring_allocation]{};
        rx_ring ring;

        ring.reset(storage, 0);
        write_header(storage, 0, rx_status_ok, 0);

        assert(ring.recover_malformed(0) == rx_recovery_result::reset);
        assert(ring.cursor() == rx_header_size);
    }

    void test_repeated_malformed_drain_is_bounded() {
        uint8_t        storage[rx_ring_allocation]{};
        rx_ring        ring;
        const uint16_t hardware_cursor = static_cast<uint16_t>(rx_ring_size - 4);

        ring.reset(storage, 0);

        for (uint32_t offset = 0; offset < rx_ring_size; offset += 16) {
            write_header(storage, static_cast<uint16_t>(offset), 0, 12);
        }

        unsigned deliveries = 0;
        unsigned drops      = 0;

        auto deliver = [&deliveries](const rx_packet&) { ++deliveries; };
        auto drop    = [&drops](uint16_t, bool dropped) {
            assert(dropped);

            ++drops;
        };

        const unsigned first =
            drain_rx(ring, hardware_cursor, rx_drain_limit, deliver, drop);

        assert(first == rx_drain_limit);
        assert(drops == rx_drain_limit);
        assert(deliveries == 0);
        assert(ring.cursor() == rx_drain_limit * 16);

        const unsigned second =
            drain_rx(ring, hardware_cursor, rx_drain_limit, deliver, drop);

        assert(second == rx_drain_limit);
        assert(drops == 2 * rx_drain_limit);
        assert(ring.cursor() == 2 * rx_drain_limit * 16);
    }
}

void test_named_register_access() {
    alignas(4) unsigned char storage[0x100]{};

    register_file registers{storage, sizeof storage};

    registers[register_file::interrupt_status] = 0x1234;

    assert(registers.read16(register_offset::interrupt_status) == 0x1234);
    assert(registers[register_file::interrupt_status] == 0x1234);

    registers[register_file::command] = 0x0c;

    assert(registers.read8(register_offset::command) == 0x0c);

    registers.write32(register_offset::rx_config, 0x00000f00);
    assert(registers[register_file::rx_config] == 0x00000f00);
}

int main() {
    static_assert(rx_ring_pages == 3);
    static_assert(sizeof(register_offset) == sizeof(uint16_t));

    assert(pci_match(nullptr) == false);
    test_rx_ownership();
    test_malformed_invalid_length_is_dropped_and_advanced();
    test_malformed_status_skips_to_aligned_next();
    test_malformed_skip_spanning_wrap_preserves_following_packet();
    test_malformed_recovery_publishes_capr();
    test_malformed_without_hardware_progress_advances_header();
    test_repeated_malformed_drain_is_bounded();
    test_tx_ownership();
    test_intx_teardown_refusal_is_sticky();
    test_intx_claim_rejects_invalid_line();
    test_named_register_access();

    uint8_t        ring[rx_ring_allocation]{};
    const uint16_t cursor    = static_cast<uint16_t>(rx_ring_size - 5);
    const uint8_t  header[]  = {static_cast<uint8_t>(rx_status_ok), 0,
                                static_cast<uint8_t>(12), 0};
    const uint8_t  payload[] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint8_t  crc[]     = {9, 10, 11, 12};

    write_ring(ring, cursor, header, sizeof header);
    write_ring(ring, static_cast<uint16_t>(cursor + sizeof header), payload,
               sizeof payload);
    write_ring(ring, static_cast<uint16_t>(cursor + sizeof header + sizeof payload), crc,
               sizeof crc);

    rx_packet packet{};

    assert(inspect_rx_packet(ring, cursor, packet) == rx_inspect_result::ready);
    assert(packet.view.length == sizeof payload);
    assert(packet.view.segment_count() == 2);
    assert(packet.view.first.length == 1);
    assert(packet.view.second.length == 7);
    assert(packet.view.first.data[0] == 1);
    assert(packet.view.second.data[6] == 8);
    assert(packet.view.next_offset == 12);
    assert(capr_for_cursor(0) == rx_ring_size - 16);

    ring[cursor]                             = 0;
    ring[(cursor + 1) & (rx_ring_size - 1u)] = 0;
    ring[(cursor + 2) & (rx_ring_size - 1u)] = 0;
    ring[(cursor + 3) & (rx_ring_size - 1u)] = 0;

    assert(inspect_rx_packet(ring, cursor, packet) == rx_inspect_result::empty);

    bounded_spsc_queue<uint32_t, 4> deferred;

    assert(deferred.push(1));
    assert(deferred.push(2));
    assert(deferred.push(3));
    assert(deferred.push(4));
    assert(!deferred.push(5));

    uint32_t value = 0;

    assert(deferred.pop(value) && value == 1);
    assert(deferred.pop(value) && value == 2);
    assert(deferred.pop(value) && value == 3);
    assert(deferred.pop(value) && value == 4);
    assert(!deferred.pop(value));

    bounded_mpsc_queue<uint32_t, 4> pending;

    assert(pending.push(10));
    assert(pending.push(11));
    assert(pending.push(12));
    assert(pending.push(13));
    assert(!pending.push(14));
    assert(pending.pop(value) && value == 10);
    assert(pending.pop(value) && value == 11);
    assert(pending.pop(value) && value == 12);
    assert(pending.pop(value) && value == 13);
    assert(!pending.pop(value));

    tx_request request{};

    request.data     = payload;
    request.physical = 0x1000;
    request.length   = sizeof payload;
    request.reclaim  = reclaim;

    assert(request.length <= tx_max_frame);
    assert(tx_status_own == (1u << 13));
    assert(tx_status_ok == (1u << 15));
}
