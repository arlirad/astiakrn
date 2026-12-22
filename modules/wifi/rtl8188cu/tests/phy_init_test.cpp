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
    using astia::rtl8188cu::rf_reg_array;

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

    // RF front end: LSSI interface select, the RF table shifted out through
    // the LSSI parameter register, interface switch restored.
    // Seed the interface switch so the restore check is not vacuous.
    io.write_u32(astia::rtl8188cu::reg_rf_interface_sw, 0x10);

    const u32 oe_before   = io.read_u32(astia::rtl8188cu::reg_rf_interface_oe);
    const u32 hssi_before = io.read_u32(astia::rtl8188cu::reg_rf_hssi_para2);
    const u32 sw_before   = io.read_u32(astia::rtl8188cu::reg_rf_interface_sw);

    const usz before_rf    = at;
    const u32 us_before_rf = wait.total_us;

    check(init_phy_rf(io, wait), "rf init succeeds");

    check(at + 4 <= io.log_count &&
              io.log[at].address == astia::rtl8188cu::reg_rf_interface_oe &&
              io.log[at + 1].address == astia::rtl8188cu::reg_rf_interface_oe &&
              io.log[at + 2].address == astia::rtl8188cu::reg_rf_hssi_para2 &&
              io.log[at + 3].address == astia::rtl8188cu::reg_rf_hssi_para2,
          "rf interface sequence");

    at += 4;

    bool rf_ok = true;
    u32  rf_us = 4; // four interface/length updates
    u32  rf_ms = 0;

    for (usz index = 0; index < sizeof rf_reg_array / sizeof rf_reg_array[0]; ++index) {
        const astia::rtl8188cu::phy_reg_pair& entry = rf_reg_array[index];

        // Delay pseudo-registers: no write, a pause instead.
        if (entry.reg >= 0xf9 && entry.reg <= 0xfe) {
            switch (entry.reg) {
            case 0xfe:
                rf_ms += 50;

                break;
            case 0xfd:
                rf_ms += 5;

                break;
            case 0xfc:
                rf_ms += 1;

                break;
            case 0xfb:
                rf_us += 75;

                break;
            case 0xfa:
                rf_us += 8;

                break;
            default:
                rf_us += 2;

                break;
            }

            continue;
        }

        const u32 expected = ((entry.reg & 0x3f) << 20) | (entry.value & 0xfffff);

        if (!expect_record(io, at, astia::rtl8188cu::reg_rf_lssi, expected, 4))
            rf_ok = false;

        rf_us += 1;
    }

    check(rf_ok, "rf table shifted out in order");
    check(expect_record(io, at, astia::rtl8188cu::reg_rf_interface_sw, sw_before, 4),
          "rf switch written back");
    check(at == io.log_count, "rf complete");
    check(at > before_rf, "rf wrote something");
    check(wait.total_us - us_before_rf == rf_us, "rf microsecond delays");
    check(wait.total_ms == rf_ms, "rf millisecond delays");

    // The interface switch is enabled around the table write and restored.
    check(io.read_u32(astia::rtl8188cu::reg_rf_interface_oe) ==
              ((oe_before & ~0x100010u) | 0x100010u),
          "rf interface enabled");
    check(io.read_u32(astia::rtl8188cu::reg_rf_hssi_para2) == (hssi_before & ~0xc00u),
          "rf 3-wire lengths cleared");
    check(io.read_u32(astia::rtl8188cu::reg_rf_interface_sw) == sw_before,
          "rf switch restored");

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
