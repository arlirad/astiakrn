#include "fake_platform.hpp"
#include "registers.hpp"
#include "transport.hpp"

#include <cstdio>

namespace {
    using astia::u32;
    using namespace astia::intel8265;
    using astia::intel8265::test::fake_platform;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    void test_prph_access() {
        fake_platform hardware;
        transport     link(hardware);

        link.write_prph(0xa030b4, 0x01010101);

        check(hardware.registers[hbus_targ_prph_waddr / 4] ==
                  ((0xa030b4 & prph_address_mask) | prph_command),
              "prph write publishes the address");
        check(hardware.registers[hbus_targ_prph_wdat / 4] == 0x01010101,
              "prph write publishes the data");

        hardware.registers[hbus_targ_prph_rdat / 4] = 0xdeadbeef;

        check(link.read_prph(0x300c) == 0xdeadbeef, "prph read returns data");
        check(hardware.registers[hbus_targ_prph_raddr / 4] == (0x300c | prph_command),
              "prph read publishes the address");
    }

    void test_nic_access() {
        fake_platform hardware;
        transport     link(hardware);

        check(link.grab_nic_access(), "grab succeeds when the clock is ready");
        check((hardware.registers[csr_gp_cntrl / 4] & gp_cntrl_mac_access_req) != 0,
              "grab requests MAC access");
        check(link.nic_awake(), "grab marks the NIC awake");

        link.release_nic_access();

        check((hardware.registers[csr_gp_cntrl / 4] & gp_cntrl_mac_access_req) == 0,
              "release drops the request");
        check(!link.nic_awake(), "release marks the NIC asleep");
    }

    void test_nic_access_timeout() {
        fake_platform hardware;

        hardware.respond_ready = false;

        transport link(hardware);

        check(!link.grab_nic_access(), "grab fails when the clock never comes");
        check(hardware.delay_us >= nic_access_timeout_us, "grab waits the full timeout");
        check(!link.nic_awake(), "failed grab leaves the NIC asleep");
    }

    void test_prepare_card_hw() {
        fake_platform hardware;
        transport     link(hardware);

        check(link.prepare_card_hw(), "card ownership is granted");
        check((hardware.registers[csr_hw_if_config / 4] & hw_if_config_pci_own) != 0,
              "ownership bit is set");
        check((hardware.registers[csr_mbox_set / 4] & mbox_set_os_alive) != 0,
              "driver reports OS alive");
    }

    void test_prepare_card_hw_timeout() {
        fake_platform hardware;

        hardware.respond_ready = false;

        transport link(hardware);

        check(!link.prepare_card_hw(), "prepare fails when ownership is never granted");
    }

    void test_apm_init() {
        fake_platform hardware;
        transport     link(hardware);

        check(link.apm_init(), "apm init succeeds");

        check((hardware.registers[csr_gp_cntrl / 4] & gp_cntrl_init_done) != 0,
              "init done is requested");
        check((hardware.registers[csr_gp_cntrl / 4] & gp_cntrl_mac_clock_ready) != 0,
              "MAC clock is ready");
        check((hardware.registers[csr_gio_chicken_bits / 4] &
               gio_chicken_l1a_no_l0s_rx) != 0,
              "L1A no-L0S workaround is set");
        check(hardware.registers[csr_dbg_hpet_mem / 4] == dbg_hpet_mem_val,
              "FH wait threshold is maximized");
        check((hardware.registers[csr_hw_if_config / 4] & hw_if_config_hap_wake) != 0,
              "HAP wake is enabled");
        check((hardware.registers[csr_gio / 4] & gio_l0s_disabled) != 0,
              "L0S is disabled");
    }

    void test_apm_stop_master() {
        fake_platform hardware;
        transport     link(hardware);

        check(link.apm_stop_master(), "master stops");
        check((hardware.registers[csr_reset / 4] & reset_stop_master) != 0,
              "stop master is requested");
        check((hardware.registers[csr_reset / 4] & reset_master_disabled) != 0,
              "master reports disabled");
    }

    void test_alive_and_mem() {
        fake_platform hardware;
        transport     link(hardware);

        hardware.registers[csr_int / 4]           = csr_int_bit_alive;
        hardware.registers[csr_ucode_drv_gp2 / 4] = 0x2000;

        check(link.wait_alive(), "alive interrupt is seen");
        check((hardware.registers[csr_int / 4] & csr_int_bit_alive) == 0,
              "alive interrupt is acknowledged");

        check(!link.read_mem(0x2000, nullptr, 0), "read_mem needs a buffer");

        check(link.grab_nic_access(), "grab for DRAM read");

        hardware.registers[hbus_targ_mem_rdat / 4] = 0xdeadbeef;

        astia::u32 words[2]{};

        check(link.read_mem(0x2000, words, 2), "DRAM read succeeds");
        check(words[0] == 0xdeadbeef && words[1] == 0xdeadbeef, "DRAM data is returned");
        check(hardware.registers[hbus_targ_mem_raddr / 4] == 0x2000,
              "DRAM address is programmed");
        link.release_nic_access();
    }

    void test_sw_reset() {
        fake_platform hardware;
        transport     link(hardware);

        link.sw_reset();

        check((hardware.registers[csr_reset / 4] & reset_sw_reset) != 0,
              "software reset is requested");
        check(hardware.delay_us >= 5000, "reset settles before returning");
    }
} // namespace

int main() {
    test_prph_access();
    test_nic_access();
    test_nic_access_timeout();
    test_prepare_card_hw();
    test_prepare_card_hw_timeout();
    test_apm_init();
    test_apm_stop_master();
    test_alive_and_mem();
    test_sw_reset();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("transport: all checks passed\n");

    return 0;
}
