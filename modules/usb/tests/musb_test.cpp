// Host unit test for the A10 MUSB peripheral driver.
//
// The driver's register access is routed to the small MUSB model below
// (ASTIA_MUSB_HOST_TEST), which keeps the endpoint FIFOs and the control
// endpoint's handshake bits.  The CDC-ACM glue is stubbed so the test can
// observe what the driver hands to the tty and feed back what the tty
// queues.

#include <astia/dev/otg_platform.hpp>
#include <astia/dev/usb_acm.hpp>

#include "../musb.hpp"

#include <cstdio>
#include <cstring>

namespace {
    using namespace astia::usb::musb;
    using astia::u16;
    using astia::u32;
    using astia::u8;

    constexpr u32 max_endpoints = 8;
    constexpr u32 fifo_bytes    = 1024;

    struct musb_model {
        u8 regs[0x500]{};
        u8 index = 0;

        u8  tx_fifo[max_endpoints][fifo_bytes]{};
        u32 tx_length[max_endpoints]{};

        u8  rx_fifo[max_endpoints][fifo_bytes]{};
        u32 rx_length[max_endpoints]{};
        u32 rx_taken[max_endpoints]{};

        u16 rx_count[max_endpoints]{};

        // Endpoint registers the driver programmed, per selected index.
        u16 txmaxp[max_endpoints]{};
        u8  txtype[max_endpoints]{};
        u8  txinterval[max_endpoints]{};
        u16 rxmaxp[max_endpoints]{};
        u8  rxtype[max_endpoints]{};

        // Everything the driver sent towards the host, per endpoint.
        u8  in_data[max_endpoints][fifo_bytes]{};
        u32 in_length[max_endpoints]{};

        u16 interrupt_tx = 0;
        u16 interrupt_rx = 0;

        u8 faddr = 0;

        void clear() {
            *this = musb_model{};
        }

        u16 csr0() const {
            return static_cast<u16>(regs[reg_txcsr] |
                                    (static_cast<u16>(regs[reg_txcsr + 1]) << 8));
        }

        void set_csr0(u16 value) {
            regs[reg_txcsr]     = static_cast<u8>(value & 0xff);
            regs[reg_txcsr + 1] = static_cast<u8>(value >> 8);
        }

        void inject_setup(const u8 (&packet)[8]) {
            for (u32 i = 0; i < 8; ++i) {
                rx_fifo[0][rx_length[0] + i] = packet[i];
            }

            rx_length[0] += 8;
            rx_count[0] = 8;

            set_csr0(static_cast<u16>(csr0() | csr0_rxpktrdy));

            interrupt_tx |= 1;

            astia::usb::musb::test::service();
        }

        void inject_ep0_out(const u8* data, u32 length) {
            for (u32 i = 0; i < length; ++i) {
                rx_fifo[0][rx_length[0] + i] = data[i];
            }

            rx_length[0] += length;
            rx_count[0] = static_cast<u16>(length);

            set_csr0(static_cast<u16>(csr0() | csr0_rxpktrdy));

            interrupt_tx |= 1;

            astia::usb::musb::test::service();
        }

        void inject_out(u32 ep, const u8* data, u32 length) {
            for (u32 i = 0; i < length; ++i) {
                rx_fifo[ep][rx_length[ep] + i] = data[i];
            }

            rx_length[ep] += length;
            rx_count[ep] = static_cast<u16>(length);

            regs[reg_rxcsr] = static_cast<u8>(regs[reg_rxcsr] | 0x01);
            interrupt_rx |= static_cast<u16>(1u << ep);

            astia::usb::musb::test::service();
        }
    } model;

    // ---- CDC-ACM glue the driver calls, captured for assertions ----
    u8  tty_input[256]{};
    u32 tty_input_length = 0;

    u8  tty_output[256]{};
    u32 tty_output_length = 0;
    u32 tty_output_taken  = 0;

    u32 failures = 0;

    void check(bool condition, const char* what) {
        if (condition)
            return;

        ++failures;
        std::printf("FAIL: %s\n", what);
    }
} // namespace

// The simulated hardware, as seen by the driver.
namespace astia::usb::musb::test_hw {
    u8 read8(u32 offset) {
        if (offset == reg_index)
            return model.index;

        if (offset == reg_faddr)
            return model.faddr;

        if (offset == reg_devctl)
            return 0x98; // B device, VBUS valid

        if (offset == reg_configdata)
            return 0xde; // dynamic FIFOs, bulk split/combine

        return model.regs[offset];
    }

    void write8(u32 offset, u8 value) {
        if (offset == reg_index) {
            model.index = value;

            return;
        }

        if (offset == reg_faddr) {
            model.faddr = value;

            return;
        }

        model.regs[offset] = value;

        if (offset == reg_txtype)
            model.txtype[model.index] = value;
        else if (offset == reg_txinterval)
            model.txinterval[model.index] = value;
        else if (offset == reg_rxtype)
            model.rxtype[model.index] = value;
    }

    u16 read16(u32 offset) {
        if (offset == reg_intrtx)
            return model.interrupt_tx;

        if (offset == reg_intrrx)
            return model.interrupt_rx;

        if (offset == reg_rxcount)
            return model.rx_count[model.index];

        return static_cast<u16>(model.regs[offset] |
                                (static_cast<u16>(model.regs[offset + 1]) << 8));
    }

    void write16(u32 offset, u16 value) {
        if (offset == reg_intrtx) {
            model.interrupt_tx &= static_cast<u16>(~value);

            return;
        }

        if (offset == reg_intrrx) {
            model.interrupt_rx &= static_cast<u16>(~value);

            return;
        }

        if (offset == reg_txcsr) {
            const u32 ep = model.index;

            // Releasing the SETUP or an OUT packet.
            if ((value & csr0_svdrxpktrdy) != 0)
                model.set_csr0(static_cast<u16>(model.csr0() & ~csr0_rxpktrdy));

            // EP0 uses CSR0's bit 1 for TXPKTRDY; the other endpoints use
            // TXCSR bit 0.
            const u16 packet_bit = ep == 0 ? csr0_txpktrdy : txcsr_txpktrdy;

            // A queued IN packet: the host takes it at once and the packet
            // joins this endpoint's capture.
            if ((value & packet_bit) != 0) {
                for (u32 i = 0; i < model.tx_length[ep]; ++i) {
                    if (model.in_length[ep] < fifo_bytes) {
                        model.in_data[ep][model.in_length[ep]] = model.tx_fifo[ep][i];

                        ++model.in_length[ep];
                    }
                }

                model.tx_length[ep] = 0;
            }
            else if (ep == 0 && (value & csr0_dataend) != 0) {
                // Status stage without a data packet: the core sends the
                // zero-length packet and raises the endpoint interrupt.
                model.interrupt_tx |= 1;
            }

            model.set_csr0(static_cast<u16>((value & (csr0_dataend | csr0_sendstall)) |
                                            (model.csr0() & csr0_rxpktrdy)));

            return;
        }

        if (offset == reg_rxcsr) {
            // Writing RXPKTRDY as zero acknowledges the packet.
            if ((value & 0x0001) == 0)
                model.regs[reg_rxcsr] = static_cast<u8>(model.regs[reg_rxcsr] & ~0x01);

            return;
        }

        model.regs[offset]     = static_cast<u8>(value & 0xff);
        model.regs[offset + 1] = static_cast<u8>(value >> 8);

        if (offset == reg_txmaxp)
            model.txmaxp[model.index] = value;
        else if (offset == reg_rxmaxp)
            model.rxmaxp[model.index] = value;
    }

    u8 fifo_read(u32 ep) {
        if (model.rx_taken[ep] >= model.rx_length[ep])
            return 0;

        return model.rx_fifo[ep][model.rx_taken[ep]++];
    }

    void fifo_write(u32 ep, u8 value) {
        if (model.tx_length[ep] < fifo_bytes) {
            model.tx_fifo[ep][model.tx_length[ep]] = value;

            ++model.tx_length[ep];
        }
    }
} // namespace astia::usb::musb::test_hw

// The kernel-side terminal the driver talks to.
namespace astia::dev {
    bool usb_acm_init(const char*) {
        return true;
    }

    u32 usb_acm_input_space() {
        return 1024;
    }

    u32 usb_acm_input(const u8* data, u32 length) {
        for (u32 i = 0; i < length && tty_input_length < sizeof tty_input; ++i) {
            tty_input[tty_input_length++] = data[i];
        }

        return length;
    }

    u32 usb_acm_output(u8* data, u32 capacity) {
        u32 count = 0;

        while (count < capacity && tty_output_taken < tty_output_length) {
            data[count++] = tty_output[tty_output_taken++];
        }

        return count;
    }

    bool usb_acm_output_pending() {
        return tty_output_taken < tty_output_length;
    }

    void usb_acm_output_done() {}

    void usb_acm_set_wake(usb_acm_wake, void*) {}

    bool otg_irq_attach(astia::arch::irq_handler) {
        return true;
    }
} // namespace astia::dev

int main() {
    // ---- GET_DESCRIPTOR(device) ----
    model.clear();
    astia::usb::musb::test::reset();

    {
        const u8 setup[8] = {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x40, 0x00};

        model.inject_setup(setup);

        check(model.in_length[0] == 18, "device descriptor is 18 bytes");
        check(model.in_data[0][0] == 0x12 && model.in_data[0][1] == 0x01,
              "device descriptor starts with its length and type");
        check((model.csr0() & csr0_dataend) != 0, "device descriptor carries DATAEND");
    }

    // ---- GET_DESCRIPTOR(configuration) ----
    model.clear();
    astia::usb::musb::test::reset();

    {
        const u8 setup[8] = {0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0x43, 0x00};

        model.inject_setup(setup);

        check(model.in_length[0] == 67, "configuration descriptor is 67 bytes");
        check(model.in_data[0][0] == 0x09 && model.in_data[0][1] == 0x02,
              "configuration descriptor starts with its length and type");
        check(model.in_data[0][2] == 67 && model.in_data[0][3] == 0x00,
              "configuration descriptor states its total length");
    }

    // ---- SET_ADDRESS ----
    model.clear();
    astia::usb::musb::test::reset();

    {
        const u8 setup[8] = {0x00, 0x05, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00};

        model.inject_setup(setup);

        check(model.faddr == 7, "SET_ADDRESS programs FADDR");
    }

    // ---- SET_CONFIGURATION ----
    model.clear();
    astia::usb::musb::test::reset();

    {
        const u8 setup[8] = {0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};

        model.inject_setup(setup);

        check(astia::usb::musb::test::configured(), "SET_CONFIGURATION configures");
        check((model.regs[reg_intrtxe] & 0x07) == 0x07,
              "notification and data IN interrupts are enabled");
        check((model.regs[reg_intrrxe] & 0x08) == 0x08, "data OUT interrupt is enabled");

        check(model.txmaxp[1] == 16 && model.txtype[1] == 0x31,
              "notification endpoint is an interrupt IN endpoint");
        check(model.txmaxp[2] == 512 && model.txtype[2] == 0x22,
              "data IN endpoint matches the descriptor");
        check(model.rxmaxp[3] == 512 && model.rxtype[3] == 0x23,
              "data OUT endpoint matches the descriptor");
    }

    // ---- bulk OUT feeds the tty ----
    tty_input_length = 0;

    {
        const u8 line[] = {'h', 'i', '\n'};

        model.inject_out(3, line, sizeof line);

        check(tty_input_length == sizeof line, "bulk OUT reaches the tty");
        check(std::memcmp(tty_input, line, sizeof line) == 0, "bulk OUT data is intact");
    }

    // ---- tty output goes out on the bulk IN endpoint ----
    tty_output_length = 2;
    tty_output[0]     = 'O';
    tty_output[1]     = 'K';
    tty_output_taken  = 0;

    astia::usb::musb::test::pump();

    check(model.in_length[2] == 2, "queued tty output is sent");
    check(model.in_data[2][0] == 'O' && model.in_data[2][1] == 'K',
          "bulk IN data is intact");

    // ---- ACM SET_LINE_CODING consumes the data stage ----
    {
        const u8 setup[8] = {0x21, 0x20, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00};

        model.inject_setup(setup);

        const u32 before    = model.rx_taken[0];
        const u8  coding[7] = {0x00, 0xc2, 0x01, 0x00, 0x00, 0x00, 0x08};

        model.inject_ep0_out(coding, sizeof coding);

        check(model.rx_taken[0] == before + sizeof coding,
              "SET_LINE_CODING data stage is consumed");
    }

    // ---- ACM SET_CONTROL_LINE_STATE is acknowledged ----
    {
        const u8 setup[8] = {0x21, 0x22, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00};

        model.inject_setup(setup);

        check((model.csr0() & csr0_sendstall) == 0,
              "SET_CONTROL_LINE_STATE is acknowledged");
    }

    // ---- SET_CONFIGURATION(0) tears the endpoints down ----
    {
        const u8 setup[8] = {0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

        model.inject_setup(setup);

        check(!astia::usb::musb::test::configured(), "SET_CONFIGURATION(0) deconfigures");
        check(model.regs[reg_intrtxe] == 0x01, "only EP0 interrupts stay enabled");
        check(model.regs[reg_intrrxe] == 0x00, "data OUT interrupt is disabled");
    }

    if (failures != 0) {
        std::printf("%u check(s) failed\n", failures);

        return 1;
    }

    std::printf("musb host test passed\n");

    return 0;
}
