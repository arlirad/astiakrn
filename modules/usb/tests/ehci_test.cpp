#include "../ehci.hpp"

#include <cassert>
#include <stdint.h>

using namespace astia::usb::ehci;

namespace {
    void test_layout() {
        assert(__builtin_offsetof(qtd, next) == 0);
        assert(__builtin_offsetof(qtd, alt_next) == 4);
        assert(__builtin_offsetof(qtd, token) == 8);
        assert(__builtin_offsetof(qtd, buffer) == 12);
        assert(__builtin_offsetof(qtd, buffer_hi) == 32);

        assert(__builtin_offsetof(qh, horizontal) == 0);
        assert(__builtin_offsetof(qh, characteristics) == 4);
        assert(__builtin_offsetof(qh, capabilities) == 8);
        assert(__builtin_offsetof(qh, current_qtd) == 12);
        assert(__builtin_offsetof(qh, next_qtd) == 16);
        assert(__builtin_offsetof(qh, alt_next_qtd) == 20);
        assert(__builtin_offsetof(qh, token) == 24);
        assert(__builtin_offsetof(qh, buffer) == 28);
        assert(__builtin_offsetof(qh, buffer_hi) == 48);

        // The controller requires 32-byte alignment of both structures.
        assert(sizeof(qtd) % 32 == 0);
        assert(sizeof(qh) % 32 == 0);
    }

    void test_token_encoding() {
        const uint32_t setup = make_token(pid_setup, 8, false, false, 3);

        assert(token_active(setup));
        assert(!token_failed(setup));
        assert(token_pid(setup) == pid_setup);
        assert(token_remaining(setup) == 8);
        assert((setup & qtd_toggle) == 0);
        assert((setup & qtd_ioc) == 0);

        const uint32_t in = make_token(pid_in, 512, true);

        assert(token_pid(in) == pid_in);
        assert(token_remaining(in) == 512);
        assert((in & qtd_toggle) != 0);
        assert((in & qtd_ioc) != 0);

        // A successful completion clears Active and carries the residual.
        uint32_t done = in & ~qtd_active;

        done &= ~(qtd_bytes_mask << qtd_bytes_shift);
        done |= 100u << qtd_bytes_shift;

        assert(!token_active(done));
        assert(!token_failed(done));
        assert(token_remaining(done) == 100);

        // An error keeps the status bits in the token.
        assert(token_failed(done | qtd_transaction_error));
        assert(token_failed(done | qtd_babble));
        assert(!token_active(done | qtd_halted));
    }

    void test_qtd_fill() {
        qtd entry{};

        fill_qtd(entry, 0x1230, link_terminate, 0xdeadbeefu, 0x40100010u);

        assert(entry.next == 0x1230);
        assert(entry.alt_next == link_terminate);
        assert(entry.token == 0xdeadbeefu);
        assert(entry.buffer[0] == 0x40100010u);

        for (unsigned i = 1; i < 5; ++i) {
            assert(entry.buffer[i] == 0);
            assert(entry.buffer_hi[i] == 0);
        }

        // Rewriting an entry must clear every stale page pointer.
        fill_qtd(entry, link_terminate, link_terminate, 0, 0x40200000u);

        assert(entry.buffer[0] == 0x40200000u);
        assert(entry.next == link_terminate);
    }

    void test_qh_programming() {
        qh head{};

        configure_qh(head, 2, 1, 64, speed_high, true, true);

        const uint32_t characteristics = head.characteristics;

        assert((characteristics & qh_address_mask) == 2);
        assert(((characteristics >> qh_endpoint_shift) & 0x0fu) == 1);
        assert(((characteristics >> qh_max_packet_shift) & 0x7ffu) == 64);
        assert(((characteristics >> qh_speed_shift) & 0x3u) == speed_high);
        assert((characteristics & qh_control_endpoint) != 0);
        assert((characteristics & qh_head_reclaim) != 0);
        assert((characteristics & qh_dtc) != 0);
        assert(((characteristics >> qh_nak_reload_shift) & 0xfu) == qh_nak_reload);
        assert(head.capabilities == qh_multiplier);

        idle_qh(head);

        assert(head.current_qtd == link_terminate);
        assert(head.next_qtd == link_terminate);
        assert(head.alt_next_qtd == link_terminate);
        assert(head.token == 0);

        submit_qh(head, 0x2000);

        assert(head.next_qtd == 0x2000);
        assert(head.current_qtd == link_terminate);

        configure_qh(head, 0, 0, 8, speed_full, false, false);

        assert((head.characteristics & qh_control_endpoint) == 0);
        assert((head.characteristics & qh_head_reclaim) == 0);
        assert(((head.characteristics >> qh_speed_shift) & 0x3u) == speed_full);
    }

    void test_interrupt_capabilities() {
        // The A10 never services a queue head whose multiplier is zero, so
        // the interrupt S-mask must never clear it.
        assert((interrupt_capabilities(speed_high) & qh_multiplier) != 0);
        assert((interrupt_capabilities(speed_high) & 0x1u) == 0);
        assert((interrupt_capabilities(speed_full) & qh_multiplier) != 0);
        assert((interrupt_capabilities(speed_full) & 0x1u) == 1);
        assert((interrupt_capabilities(speed_low) & qh_multiplier) != 0);
    }

    void test_link_types() {
        assert(link_terminate == 1u);
        assert(link_type_qh == 2u);
    }

    void test_data_toggle_advance() {
        // R1's cross-driver note on #1170: a short packet completes a
        // successful transaction, so it flips the toggle exactly like a full
        // packet.  It only fails to initialize a new sequence.
        assert(astia::usb::advance_data_toggle(false, 31, 64) == true);
        assert(astia::usb::advance_data_toggle(true, 36, 64) == false);
        assert(astia::usb::advance_data_toggle(false, 64, 64) == true);
        assert(astia::usb::advance_data_toggle(true, 64, 64) == false);
        // One flip per packet: two packets land back on the original bit.
        assert(astia::usb::advance_data_toggle(false, 128, 64) == false);
        assert(astia::usb::advance_data_toggle(true, 128, 64) == true);
        assert(astia::usb::advance_data_toggle(false, 65, 64) == false);
        // A zero-length packet is acknowledged, so it flips too (#1176).
        assert(astia::usb::advance_data_toggle(false, 0, 64) == true);
        assert(astia::usb::advance_data_toggle(true, 0, 64) == false);
        // No packet size: nothing to count.
        assert(astia::usb::advance_data_toggle(false, 8, 0) == false);
        // Rounding up must not overflow: 0xffffffff / 512 rounds to an even
        // packet count, so the toggle stays put instead of wrapping to zero.
        assert(astia::usb::advance_data_toggle(false, 0xffffffffu, 512) == false);
        assert(astia::usb::advance_data_toggle(true, 0xffffffffu, 512) == true);
    }

    void test_port_ownership() {
        port_ownership port;

        // Nothing attached: no action.
        assert(port.step() == port_action::none);

        // Connected and EHCI-owned: reset first.
        port.observe(true, false);
        assert(port.step() == port_action::reset);

        // An enabled port needs no further work.
        port.reset_finished(true);
        assert(port.step() == port_action::none);

        // A reset that did not enable the port hands it to the companion.
        port_ownership full_speed;

        full_speed.observe(true, false);
        full_speed.reset_finished(false);
        assert(full_speed.step() == port_action::hand_off);

        // The handoff counts only when the POWNER read-back stuck.
        full_speed.handoff_finished(true);
        assert(full_speed.step() == port_action::none);

        // Without a companion the bit is read-only: give up instead of
        // resetting in a loop.
        port_ownership no_companion;

        no_companion.observe(true, false);
        no_companion.reset_finished(false);
        assert(no_companion.step() == port_action::hand_off);
        no_companion.handoff_finished(false);
        assert(no_companion.step() == port_action::none);

        // A disconnect clears the attempt so a reconnect retries.
        no_companion.observe(false, false);
        no_companion.observe(true, false);
        assert(no_companion.step() == port_action::reset);

        // A companion-owned port is left alone.
        port_ownership companion;

        companion.observe(true, true);
        assert(companion.step() == port_action::none);
    }
} // namespace

int main() {
    test_layout();
    test_token_encoding();
    test_qtd_fill();
    test_qh_programming();
    test_interrupt_capabilities();
    test_link_types();
    test_data_toggle_advance();
    test_port_ownership();

    return 0;
}
