#include "mvm.hpp"

#include <cstdio>

namespace {
    using astia::u8;
    using astia::usz;
    using namespace astia::intel8265;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    bool equals(const u8* left, const u8* right, usz length) {
        for (usz index = 0; index < length; ++index) {
            if (left[index] != right[index])
                return false;
        }

        return true;
    }
} // namespace

int main() {
    u8 command[32];

    build_tx_ant_cmd(3, command);

    const u8 expected_ant[] = {0x03, 0x00, 0x00, 0x00};

    check(equals(command, expected_ant, sizeof expected_ant), "TX antenna payload");

    // Values captured from a working iwlwifi run on the same 8265.
    build_phy_cfg_cmd(0x330018, 0x88e10db, 0xb02909b, command);

    const u8 expected_phy[] = {0x18, 0x00, 0x33, 0x00, 0xdb, 0x10,
                               0x8e, 0x08, 0x9b, 0x90, 0x02, 0x0b};

    check(equals(command, expected_phy, sizeof expected_phy), "PHY config payload");

    build_mcc_update_cmd(0x0044, 0x7, 0x11223344, command);

    check(command[0] == 0x44 && command[1] == 0x00, "MCC country code is little endian");
    check(command[2] == 0x7, "MCC source id");
    check(command[3] == 0, "MCC reserved byte");
    check(command[4] == 0x44 && command[5] == 0x33 && command[6] == 0x22 &&
              command[7] == 0x11,
          "MCC key is little endian");

    for (usz index = 8; index < mcc_update_cmd_bytes; ++index) {
        check(command[index] == 0, "MCC reserved tail is zero");
    }

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("mvm commands: all checks passed\n");

    return 0;
}
