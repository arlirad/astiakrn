#include "fake_platform.hpp"
#include "registers.hpp"
#include "rx.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;
    using namespace astia::intel8265;
    using astia::intel8265::test::fake_platform;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    u32 read_le32(const u8* data) {
        return static_cast<u32>(data[0]) | (static_cast<u32>(data[1]) << 8) |
               (static_cast<u32>(data[2]) << 16) | (static_cast<u32>(data[3]) << 24);
    }

    class fake_rx_dma final : public dma_regions {
        public:
        static constexpr usz slot_bytes = 0x100000;
        static constexpr usz slot_max   = 3;

        u8  storage[slot_bytes * slot_max]{};
        u64 base    = 0x2'0000'0000ull;
        usz regions = 0;
        usz fail_at = 0;

        bool region(usz slot, usz bytes, span<u8>& host, u64& device) override {
            ++regions;

            if (fail_at != 0 && regions == fail_at)
                return false;

            if (slot >= slot_max || bytes > slot_bytes)
                return false;

            host   = span<u8>(storage + slot * slot_bytes, bytes);
            device = base + slot * slot_bytes;

            return true;
        }
    };

    void test_init() {
        fake_platform hardware;
        fake_rx_dma   dma;
        transport     link(hardware);
        rx_queue      queue(link, dma);

        for (usz index = 0; index < rx_queue::status_bytes; ++index) {
            dma.storage[fake_rx_dma::slot_bytes + index] = 0xaa;
        }

        check(queue.init(), "RX queue initializes");

        const u64 rbd_device     = dma.base;
        const u64 status_device  = dma.base + fake_rx_dma::slot_bytes;
        const u64 buffers_device = dma.base + 2 * fake_rx_dma::slot_bytes;

        bool entries_ok = true;

        for (usz index = 0; index < rx_queue_size; ++index) {
            const u32 expected =
                static_cast<u32>((buffers_device + index * rx_buffer_bytes) >> 8);

            if (read_le32(dma.storage + index * 4) != expected)
                entries_ok = false;
        }

        check(entries_ok, "every RBD points at its receive buffer");
        check(hardware.registers[fh_rscsr_chnl0_rbdcb_base / 4] ==
                  static_cast<u32>(rbd_device >> 8),
              "RBD ring base is programmed");
        check(hardware.registers[fh_rscsr_chnl0_stts_wptr / 4] ==
                  static_cast<u32>(status_device >> 4),
              "status block address is programmed");

        const u32 expected_config =
            fh_rcsr_rx_config_chnl_enable | fh_rcsr_chnl0_rx_ignore_rxf_empty |
            fh_rcsr_chnl0_rx_irq_dest_host | fh_rcsr_rx_config_rb_size_4k |
            (rx_rb_timeout << fh_rcsr_rx_config_irq_rbth_pos) |
            (8u << fh_rcsr_rx_config_rbdcb_size_pos);

        check(hardware.registers[fh_mem_rcsr_chnl0_config / 4] == expected_config,
              "RX DMA is enabled with the expected configuration");

        bool status_zeroed = true;

        for (usz index = 0; index < rx_queue::status_bytes; ++index) {
            if (dma.storage[fake_rx_dma::slot_bytes + index] != 0)
                status_zeroed = false;
        }

        check(status_zeroed, "status block is cleared");
        check(hardware.registers[fh_rscsr_chnl0_wptr / 4] == 248,
              "255 buffers are advertised, rounded down to 248");
    }

    void test_receive() {
        fake_platform hardware;
        fake_rx_dma   dma;
        transport     link(hardware);
        rx_queue      queue(link, dma);

        check(queue.init(), "RX queue initializes for receive");

        u8* status = dma.storage + fake_rx_dma::slot_bytes;

        status[0] = 1;

        u8* frame = dma.storage + 2 * fake_rx_dma::slot_bytes;

        const u32 length = 12;

        frame[0]  = static_cast<u8>(length);
        frame[4]  = 0x11;
        frame[5]  = 0x22;
        frame[8]  = 0xaa;
        frame[11] = 0xbb;

        rx_packet packet;

        check(queue.next(packet), "a frame is available");
        check(packet.cmd == 0x11 && packet.group == 0x22, "header decoded");
        check(packet.length == length && packet.payload_length == length - 4,
              "lengths decoded");
        check(packet.payload[0] == 0xaa && packet.payload[3] == 0xbb,
              "payload points at the frame body");

        queue.release();

        check(!queue.next(packet), "the ring is empty after release");
        check(hardware.registers[fh_rscsr_chnl0_wptr / 4] == 0,
              "write pointer is updated");
    }

    void test_receive_spanning() {
        fake_platform hardware;
        fake_rx_dma   dma;
        transport     link(hardware);
        rx_queue      queue(link, dma);

        check(queue.init(), "RX queue initializes for a large frame");

        u8* status = dma.storage + fake_rx_dma::slot_bytes;

        status[0] = 2;

        // The length field excludes itself, so this frame still spans two RBs.
        const u32 length = rx_buffer_bytes + 4;

        u8* first  = dma.storage + 2 * fake_rx_dma::slot_bytes;
        u8* second = first + rx_buffer_bytes;

        first[0]  = static_cast<u8>(length);
        first[1]  = static_cast<u8>(length >> 8);
        first[4]  = 0x42;
        second[0] = 0x99;

        astia::u8 buffer[rx_buffer_bytes * 2]{};
        rx_packet packet;

        check(queue.next_frame(span<u8>(buffer, sizeof buffer), packet),
              "a frame spanning two RBs is reassembled");
        check(packet.cmd == 0x42, "header comes from the first RB");
        check(packet.payload_length == length - 4, "total length is used");
        check(packet.payload[rx_buffer_bytes - 8] == 0x99,
              "continuation bytes follow the first RB");
    }

    void test_failure() {
        fake_platform hardware;
        fake_rx_dma   dma;
        transport     link(hardware);
        rx_queue      queue(link, dma);

        dma.fail_at = 2;

        check(!queue.init(), "a DMA region failure aborts");
        check(hardware.registers[fh_mem_rcsr_chnl0_config / 4] == 0,
              "hardware is untouched after a failure");
    }
} // namespace

int main() {
    test_init();
    test_receive();
    test_receive_spanning();
    test_failure();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("rx queue: all checks passed\n");

    return 0;
}
