#include "fake_platform.hpp"
#include "registers.hpp"
#include "tx.hpp"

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

    class fake_dma final : public dma_regions {
        public:
        static constexpr usz slot_bytes = 0x40000;
        static constexpr usz slot_max   = 8;

        u8  storage[slot_bytes * slot_max]{};
        u64 base    = 0x3'0000'0000ull;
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
        fake_dma      dma;
        transport     link(hardware);
        tx_queue      queue(link, dma);

        // The scheduler's SRAM base, read back through the PRPH window.
        hardware.registers[hbus_targ_prph_rdat / 4] = 0x1000;

        check(queue.init(), "command queue initializes");

        const u64 tfd_device = dma.base + tx_queue::region_tfd * fake_dma::slot_bytes;
        const u64 bc_device  = dma.base + tx_queue::region_bc * fake_dma::slot_bytes;

        check(hardware.registers[fh_mem_cbbc_queue(tx_queue::queue_id) / 4] ==
                  static_cast<u32>(tfd_device >> 8),
              "CBBC points at the TFD ring");
        check(hardware.prph_value(scd_dram_base_addr) ==
                  static_cast<u32>(bc_device >> 10),
              "SCD DRAM base points at the byte-count table");
        check(hardware.prph_value(scd_queue_status_bits(tx_queue::queue_id)) ==
                  ((1u << scd_queue_stts_pos_active) |
                   (tx_queue::fifo << scd_queue_stts_pos_txf) |
                   (1u << scd_queue_stts_pos_wsl) | scd_queue_stts_mask),
              "SCD queue is activated on its FIFO");
        check(hardware.prph_value(scd_en_ctrl) == (1u << tx_queue::queue_id),
              "SCD queue is enabled");
        check(hardware.prph_value(scd_txfact) == 0xff, "TX FIFOs are activated");
        check(hardware.registers[fh_tcsr_chnl_tx_config(0) / 4] ==
                  (fh_tx_config_dma_enable | fh_tx_credit_enable),
              "TX DMA channel is enabled");
        check(hardware.registers[fh_tx_chicken_bits_reg / 4] ==
                  fh_tx_chicken_scd_auto_retry,
              "SCD auto retry is enabled");
        check(hardware.mem_value(0x1000 + scd_context_queue_offset(tx_queue::queue_id)) ==
                  0,
              "window size context word is zeroed first");
        check(hardware.mem_value(0x1000 + scd_context_queue_offset(tx_queue::queue_id) +
                                 4) == ((64 & 0x7f) | ((64 & 0x7f) << 16)),
              "window size and frame limit are programmed");
    }

    void test_failure() {
        fake_platform hardware;
        fake_dma      dma;
        transport     link(hardware);
        tx_queue      queue(link, dma);

        dma.fail_at = 1;

        check(!queue.init(), "a DMA region failure aborts");
        check(hardware.registers[fh_mem_cbbc_queue(tx_queue::queue_id) / 4] == 0,
              "hardware is untouched after a failure");
    }
} // namespace

int main() {
    test_init();
    test_failure();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("command queue: all checks passed\n");

    return 0;
}
