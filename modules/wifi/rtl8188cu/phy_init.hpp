#pragma once

#include <astia/common.hpp>

#include "chip.hpp"
#include "transport.hpp"

namespace astia::rtl8188cu {
    /// PHY interface registers from the MAC table
    /// (_rtl92cu_phy_config_mac_with_headerfile).  Byte writes.
    bool init_phy_mac(register_io& io, delay& wait);

    /// Baseband bring-up (rtl92cu_phy_bb_config): AFE/PLL and RF-block
    /// enables, then the baseband and AGC tables.  The TX-power table is
    /// stored by the EFUSE/DM code and the RF front end is configured by the
    /// RF slice, so both are left out here.
    bool init_phy_bb(register_io& io, delay& wait);

    /// RF front end (rtl92cu_phy_rf6052_config): enable the LSSI path for
    /// RF path A, shift the RF register table out through it, then restore
    /// the interface switch.
    bool init_phy_rf(register_io& io, delay& wait);
} // namespace astia::rtl8188cu
