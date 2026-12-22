#include "chip.hpp"
#include "fake_register_io.hpp"
#include "mac_init.hpp"
#include "registers.hpp"

#include <cstdio>

namespace {
    using astia::u32;
    using astia::rtl8188cu::chip_kind;
    using astia::rtl8188cu::chip_version;
    using astia::rtl8188cu::decode_chip_version;
    using astia::rtl8188cu::init_mac;
    using astia::rtl8188cu::mac_options;
    using astia::rtl8188cu::tx_sele_hq;
    using astia::rtl8188cu::tx_sele_lq;
    using astia::rtl8188cu::tx_sele_nq;
    using astia::rtl8188cu::test::fake_register_io;

    // Register map mirror: the test states the address so a typo in the
    // register header is caught too.
    constexpr u32 reg_llt_init  = astia::rtl8188cu::reg_llt_init;
    constexpr u32 reg_pbp       = astia::rtl8188cu::reg_pbp;
    constexpr u32 reg_rqpn      = astia::rtl8188cu::reg_rqpn;
    constexpr u32 reg_rqpn_npq  = astia::rtl8188cu::reg_rqpn_npq;
    constexpr u32 reg_rcr       = astia::rtl8188cu::reg_rcr;
    constexpr u32 reg_bcn_ctrl  = astia::rtl8188cu::reg_bcn_ctrl;
    constexpr u32 reg_bcntcfg   = astia::rtl8188cu::reg_bcntcfg;
    constexpr u32 reg_ampdu_min = astia::rtl8188cu::reg_ampdu_min_space;
    constexpr u32 reg_bcn_max   = astia::rtl8188cu::reg_bcn_max_err;
    constexpr u32 reg_himr      = astia::rtl8188cu::reg_himr;
    constexpr u32 reg_himre     = astia::rtl8188cu::reg_himre;
    constexpr u32 reg_trxdma    = astia::rtl8188cu::reg_trxdma_ctrl;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    void check_write(fake_register_io& io, u32 address, u32 expected, const char* text) {
        u32 value = 0;

        if (!io.last_write(address, value)) {
            std::printf("FAIL %s: no write\n", text);
            ++failures;

            return;
        }

        if (value != expected) {
            std::printf("FAIL %s: %x != %x\n", text, value, expected);
            ++failures;
        }
    }

    chip_version production_8188() {
        return decode_chip_version(0, 0);
    }
} // namespace

int main() {
    // The tablet configuration: 8188CU, two bulk OUT endpoints.
    {
        fake_register_io io;
        mac_options      options{production_8188(), 2, tx_sele_hq | tx_sele_lq};

        check(init_mac(io, options), "init_mac succeeds");

        // LLT: boundary-1 chain entries + terminator + ring entries + ring
        // close = 256 writes for a 0xF9 boundary.
        check(io.count_writes(reg_llt_init) == 256, "llt writes every entry");

        check_write(io, reg_pbp, 0x11, "pbp page size");
        check_write(io, reg_rqpn, 0x80e70809, "rqpn split");
        check_write(io, reg_rqpn_npq, 0, "no normal queue");
        check_write(io, reg_rcr, 0xf000690e, "rcr filters");
        check_write(io, reg_bcn_ctrl, 0x1010, "beacon control");
        check_write(io, reg_bcntcfg, 0x660f, "beacon config normal chip");
        check_write(io, reg_ampdu_min, 0x0a, "1t min space");
        check_write(io, reg_bcn_max, 0xff, "beacon max error");
        check_write(io, reg_himr, 0, "interrupts masked");
        check_write(io, reg_himre, 0, "interrupts masked ext");
    }

    // 2T2R die: the wider minimum spacing.
    {
        fake_register_io io;
        mac_options      options{decode_chip_version(astia::rtl8188cu::type_id, 0), 2,
                            tx_sele_hq | tx_sele_lq};

        check(options.chip.is_92c(), "92c chip");
        check(init_mac(io, options), "92c init_mac succeeds");
        check_write(io, reg_ampdu_min, 0x13, "2t min space");
    }

    // One OUT endpoint maps every queue onto the high queue.
    {
        fake_register_io io;
        mac_options      options{production_8188(), 1, tx_sele_hq};

        check(init_mac(io, options), "one endpoint init_mac succeeds");
        check_write(io, reg_trxdma, 0xfff0, "one endpoint all high");
        check_write(io, reg_rqpn, 0x80e70011, "one endpoint rqpn");
    }

    // Two OUT endpoints with a high/normal split.
    {
        fake_register_io io;
        mac_options      options{production_8188(), 2, tx_sele_hq | tx_sele_nq};

        check(init_mac(io, options), "hq+nq init_mac succeeds");
        check_write(io, reg_trxdma, 0xfaf0, "hq+nq mapping");
    }

    // An endpoint count the queue mapping does not know is refused.
    {
        fake_register_io io;
        mac_options      options{production_8188(), 4, tx_sele_hq};

        check(!init_mac(io, options), "four endpoints refused");
    }

    if (failures != 0) {
        std::printf("%d mac init test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS mac_init_unit\n");

    return 0;
}
