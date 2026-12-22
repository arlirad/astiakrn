#include "fake_register_io.hpp"
#include "phy_init.hpp"
#include "phy_tables.hpp"
#include "registers.hpp"

#include <cstdio>

namespace {
    using astia::u32;
    using astia::u8;
    using astia::usz;
    using astia::rtl8188cu::init_phy_bb;
    using astia::rtl8188cu::init_phy_mac;
    using astia::rtl8188cu::phy_reg_pair;
    using astia::rtl8188cu::test::fake_delay;
    using astia::rtl8188cu::test::fake_register_io;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    /// One expected register write at the current log position.
    bool expect_record(fake_register_io& io, usz& at, u32 address, u32 value, u8 width) {
        if (at >= io.log_count)
            return false;

        const auto& record = io.log[at++];

        return record.address == address && record.value == value &&
               record.width == width;
    }

    /// The whole table, in order, at the current log position.
    template <usz N>
    bool expect_table(fake_register_io& io, usz& at, const phy_reg_pair (&table)[N],
                      u8 width) {
        for (usz index = 0; index < N; ++index) {
            if (!expect_record(io, at, table[index].reg, table[index].value, width))
                return false;
        }

        return true;
    }
} // namespace

int main() {
    using astia::rtl8188cu::agc_table_array;
    using astia::rtl8188cu::bb_reg_array;
    using astia::rtl8188cu::mac_reg_array;

    fake_register_io io;
    fake_delay       wait;

    usz at = 0;

    // MAC: the PHY interface table as byte writes.
    check(init_phy_mac(io, wait), "mac init succeeds");
    check(expect_table(io, at, mac_reg_array, 1), "mac table in order");
    check(at == io.log_count, "mac table complete");

    // Baseband: AFE/RF enables, then the baseband and AGC tables as 32-bit
    // writes.
    const usz before = at;

    check(init_phy_bb(io, wait), "bb init succeeds");

    check(expect_record(io, at, astia::rtl8188cu::reg_sys_func_en, 0x2003, 2),
          "bb clock enable");
    check(expect_record(io, at, astia::rtl8188cu::reg_afe_pll_ctrl, 0x83, 1),
          "afe pll low");
    check(expect_record(io, at, astia::rtl8188cu::reg_afe_pll_ctrl + 1, 0xdb, 1),
          "afe pll high");
    check(expect_record(io, at, astia::rtl8188cu::reg_rf_ctrl, 0x7, 1),
          "rf block enable");
    check(expect_record(io, at, astia::rtl8188cu::reg_sys_func_en, 0x17, 1),
          "bb reset release");
    check(expect_record(io, at, 0x87c, 0, 4), "rf isolation release");
    check(expect_record(io, at, astia::rtl8188cu::reg_ldohci12_ctrl, 0x0f, 1),
          "ldo 1.2 enable");
    check(expect_record(io, at, astia::rtl8188cu::reg_afe_xtal_ctrl + 1, 0x80, 1),
          "xtal enable");

    check(expect_table(io, at, bb_reg_array, 4), "bb table in order");
    check(expect_table(io, at, agc_table_array, 4), "agc table in order");
    check(at == io.log_count, "bb tables complete");

    // One microsecond after every table entry (the vendor udelay(1)).
    const usz entries = sizeof mac_reg_array / sizeof mac_reg_array[0] +
                        sizeof bb_reg_array / sizeof bb_reg_array[0] +
                        sizeof agc_table_array / sizeof agc_table_array[0];

    check(wait.total_us == entries, "one delay per entry");
    check(before == sizeof mac_reg_array / sizeof mac_reg_array[0],
          "mac log starts the bb log");

    // A failing register write aborts the table.
    {
        fake_register_io broken;
        fake_delay       broken_wait;

        broken.fail_address = astia::rtl8188cu::reg_sys_func_en;

        check(!init_phy_bb(broken, broken_wait), "bb failure propagates");
    }

    if (failures != 0) {
        std::printf("%d phy init test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS phy_init_unit\n");

    return 0;
}
