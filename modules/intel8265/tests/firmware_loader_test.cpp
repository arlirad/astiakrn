#include "fake_platform.hpp"
#include "firmware_loader.hpp"
#include "registers.hpp"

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

    class fake_dma final : public dma_allocator {
        public:
        static constexpr usz storage_max = 0x40000;

        u8  storage[storage_max]{};
        usz allocations = 0;
        usz fail_at     = 0;
        usz last_bytes  = 0;
        u64 base        = 0x1'0000'0000ull;

        bool allocate(usz bytes, span<u8>& host, u64& device) override {
            ++allocations;

            if (fail_at != 0 && allocations == fail_at)
                return false;

            last_bytes = bytes;
            host       = span<u8>(storage, bytes);
            device     = base + allocations * 0x100000ull;

            return true;
        }

        void release() override {}
    };

    struct section_seed {
        u32 offset;
        usz length;
    };

    struct image_fixture {
        static constexpr usz payload_max = 0x40000;

        u8             payload[payload_max]{};
        firmware_image image;

        image_fixture(const section_seed* seeds, usz count) {
            usz cursor = 0;

            for (usz index = 0; index < count; ++index) {
                image.sections[index].offset = seeds[index].offset;
                image.sections[index].data =
                    span<const u8>(payload + cursor, seeds[index].length);

                for (usz byte = 0; byte < seeds[index].length; ++byte) {
                    payload[cursor + byte] = static_cast<u8>(cursor + byte);
                }

                cursor += seeds[index].length;
            }

            image.count = count;
        }
    };

    void test_single_chunk() {
        fake_platform   hardware;
        fake_dma        dma;
        transport       link(hardware);
        firmware_loader loader(link, dma);

        const section_seed seeds[] = {{0x1000, 8}};
        image_fixture      fixture(seeds, 1);

        check(loader.load(fixture.image), "single chunk loads");

        check(hardware.registers[fh_srvc_chnl_sram_addr(fh_srvc_chnl) / 4] == 0x1000,
              "section destination is programmed");
        check(hardware.registers[fh_tfdib_ctrl0(fh_srvc_chnl) / 4] ==
                  static_cast<u32>(dma.base + 0x100000ull),
              "DMA low address is programmed");
        check(hardware.registers[fh_tfdib_ctrl1(fh_srvc_chnl) / 4] ==
                  ((1u << fh_tfdib_reg1_addr_bitshift) | 8u),
              "DMA high address and length are programmed");
        check(hardware.registers[fh_tcsr_chnl_tx_buf_sts(fh_srvc_chnl) / 4] ==
                  ((1u << fh_tx_buf_sts_pos_tb_num) | (1u << fh_tx_buf_sts_pos_tb_idx) |
                   fh_tx_buf_sts_tfdb_valid),
              "TFD buffer is marked valid");
        check(hardware.registers[fh_tcsr_chnl_tx_config(fh_srvc_chnl) / 4] ==
                  (fh_tx_config_dma_enable | fh_tx_config_cirq_host_endtfd),
              "DMA is enabled");
        check(dma.storage[3] == fixture.payload[3], "chunk is copied to DMA memory");
        check(hardware.prph_value(prph_wfpm_gp2) == 0x01010101, "WFPM GP2 is programmed");
        check(hardware.prph_value(prph_release_cpu_reset) == release_cpu_reset_bit,
              "CPU reset is released");
    }

    void test_cpu_passes() {
        fake_platform   hardware;
        fake_dma        dma;
        transport       link(hardware);
        firmware_loader loader(link, dma);

        const section_seed seeds[] = {
            {0x1000, 4}, {0x2000, 4},           {cpu1_cpu2_separator, 0},
            {0x3000, 4}, {paging_separator, 0}, {0x4000, 4},
        };
        image_fixture fixture(seeds, 6);

        check(loader.load(fixture.image), "multi-CPU image loads");

        check(dma.allocations == 3,
              "both CPUs load their sections and stop at the paging separator");
        check(hardware.status_log_count == 5, "five load-status updates");
        check(hardware.status_log[0] == 0x1, "CPU1 first section bit");
        check(hardware.status_log[1] == 0x3, "CPU1 mask accumulates");
        check(hardware.status_log[2] == 0xffff, "CPU1 status is sealed");
        check(hardware.status_log[3] == 0x1ffff, "CPU2 shifts into the upper half");
        check(hardware.status_log[4] == 0xffffffff, "CPU2 status is sealed");
    }

    void test_chunking() {
        fake_platform   hardware;
        fake_dma        dma;
        transport       link(hardware);
        firmware_loader loader(link, dma);

        const section_seed seeds[] = {{0x1000, fh_tb_max_length + 0x10000}};
        image_fixture      fixture(seeds, 1);

        check(loader.load(fixture.image), "large section loads");

        check(dma.allocations == 2, "a large section is split into chunks");
        check(dma.last_bytes == 0x10000, "the trailing chunk keeps its size");
        check(hardware.registers[fh_srvc_chnl_sram_addr(fh_srvc_chnl) / 4] ==
                  0x1000 + fh_tb_max_length,
              "the destination advances by the chunk size");
    }

    void test_dma_failure() {
        fake_platform   hardware;
        fake_dma        dma;
        transport       link(hardware);
        firmware_loader loader(link, dma);

        dma.fail_at = 1;

        const section_seed seeds[] = {{0x1000, 8}};
        image_fixture      fixture(seeds, 1);

        check(!loader.load(fixture.image), "a DMA allocation failure aborts");
    }

    void test_completion_timeout() {
        fake_platform hardware;

        hardware.complete_fh = false;

        fake_dma        dma;
        transport       link(hardware);
        firmware_loader loader(link, dma);

        const section_seed seeds[] = {{0x1000, 8}};
        image_fixture      fixture(seeds, 1);

        check(!loader.load(fixture.image), "a missing DMA completion aborts");
        check(hardware.delay_us >= fh_tx_timeout_us, "the loader waits the full timeout");
    }

    void test_no_nic_access() {
        fake_platform hardware;

        hardware.respond_ready = false;

        fake_dma        dma;
        transport       link(hardware);
        firmware_loader loader(link, dma);

        const section_seed seeds[] = {{0x1000, 8}};
        image_fixture      fixture(seeds, 1);

        check(!loader.load(fixture.image), "no MAC access means no upload");
        check(dma.allocations == 0, "nothing is DMAed without MAC access");
    }
} // namespace

int main() {
    test_single_chunk();
    test_cpu_passes();
    test_chunking();
    test_dma_failure();
    test_completion_timeout();
    test_no_nic_access();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("firmware loader: all checks passed\n");

    return 0;
}
