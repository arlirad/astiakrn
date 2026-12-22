#pragma once

#include <astia/common.hpp>

// AXP209 PMIC on I2C0 (PB0/PB1, address 0x34), bit-banged: the A10 port has
// no I2C driver yet and the board's WiFi rail is one of its LDOs.
namespace astia::plat::sun4i::axp209 {
    /// Registers that describe the board's power state.
    struct state {
        u8   chip_id        = 0;  ///< 0x03: 0x41 on an AXP209
        u8   power_status   = 0;  ///< 0x00
        u8   output_control = 0;  ///< 0x12: DCDC/LDO enables
        u8   ldo2           = 0;  ///< 0x28: voltage setting
        u8   ldo3           = 0;  ///< 0x29
        u8   ldo4           = 0;  ///< 0x2a
        u8   gpio[6]        = {}; ///< 0x90-0x95: GPIO control and state
        bool valid          = false;
    };

    /// Enable bits in the output-control register (0x12).
    constexpr u8 output_ldo2 = 1u << 2;
    constexpr u8 output_ldo4 = 1u << 3;
    constexpr u8 output_ldo3 = 1u << 6;

    /// Read the AXP209 state over the bit-banged bus.
    state probe();

    /// Switch the given output-control bits on or off and report whether the
    /// read-back shows them in the requested state.
    bool set_output(u8 mask, bool enabled);
} // namespace astia::plat::sun4i::axp209
