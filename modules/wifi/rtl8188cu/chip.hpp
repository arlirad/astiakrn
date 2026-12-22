#pragma once

#include <astia/common.hpp>

namespace astia::rtl8188cu {
    /// Which die of the shared RTL8192C family answered, decoded from the
    /// REG_SYS_CFG straps.
    enum class chip_kind : u8 {
        unknown,
        rtl8188cu, ///< 1T1R (the tablet's module)
        rtl8192cu, ///< 2T2R
    };

    /// Everything the bring-up needs to know about the die: the firmware
    /// image and the PHY/BB configuration depend on it.
    struct chip_version {
        chip_kind kind          = chip_kind::unknown;
        bool      test_chip     = false;
        bool      umc           = false;
        bool      b_cut         = false;
        bool      one_tx_two_rx = false;

        bool is_92c() const {
            return kind == chip_kind::rtl8192cu;
        }

        bool valid() const {
            return kind != chip_kind::unknown;
        }
    };

    /// `sys_cfg` is REG_SYS_CFG, `hpon_fsm` REG_HPON_FSM.  Mirrors
    /// rtl92c_read_chip_version() from the vendor/rtlwifi drivers.
    chip_version decode_chip_version(u32 sys_cfg, u32 hpon_fsm);

    /// Stable short name for logs ("8188cu", "8192cu", ...).
    const char* chip_name(const chip_version& value);
} // namespace astia::rtl8188cu
