#pragma once

#include <astia/common.hpp>

namespace astia::intel8265 {
    // Host command ids from iwlwifi's command enums.
    inline constexpr u8 hcmd_tx_ant     = 0x98;
    inline constexpr u8 hcmd_phy_cfg    = 0x6a;
    inline constexpr u8 hcmd_mcc_update = 0xc8;

    inline constexpr usz tx_ant_cmd_bytes     = 4;
    inline constexpr usz phy_cfg_cmd_bytes    = 12;
    inline constexpr usz mcc_update_cmd_bytes = 28;

    /// struct iwl_tx_ant_cfg_cmd: the valid antenna bitmap.
    void build_tx_ant_cmd(u32 valid, u8 out[tx_ant_cmd_bytes]);

    /// struct iwl_phy_cfg_cmd_v1: phy config plus calibration triggers.
    void build_phy_cfg_cmd(u32 phy_cfg, u32 flow_trigger, u32 event_trigger,
                           u8 out[phy_cfg_cmd_bytes]);

    /// struct iwl_mcc_update_cmd: regulatory update with no channel list.
    void build_mcc_update_cmd(u16 mcc, u8 source_id, u32 key,
                              u8 out[mcc_update_cmd_bytes]);
} // namespace astia::intel8265
