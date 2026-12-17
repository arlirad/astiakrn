#pragma once

#include <astia/common.hpp>

namespace astia::intel8265 {
    // Host command order captured from iwlwifi running on the same 8265
    // (FW 36).  The boot phase is NVM_ACCESS x15 (init image), then
    // TX_ANT, PHY_CONFIGURATION and MCC_UPDATE on the runtime image.  The
    // interface-start phase continues with FW_PAGING_BLOCK, SHARED_MEM_CFG
    // (group 2), SF_CFG, TX_ANT, PHY_DB, PHY_CONFIGURATION, BT_CONFIG,
    // DQA_ENABLE (group 5), SCD_QUEUE_CFG, ADD_STA, temperature/CTDP/LTR/
    // power tables, MCC_UPDATE, SCAN_CFG, LEDS, MAC_CONTEXT and beacon
    // filtering.  Commands outside the legacy group use the wide header.

    // Host command ids from iwlwifi's command enums.
    inline constexpr u8 hcmd_tx_ant     = 0x98;
    inline constexpr u8 hcmd_phy_cfg    = 0x6a;
    inline constexpr u8 hcmd_mcc_update = 0xc8;

    inline constexpr u8 hcmd_paging_block  = 0x4f;
    inline constexpr u8 hcmd_shared_mem    = 0x00;
    inline constexpr u8 group_shared_mem   = 0x02;
    inline constexpr u8 hcmd_phy_db        = 0x6c;
    inline constexpr u8 hcmd_bt_config     = 0x9b;
    inline constexpr u8 hcmd_dqa_enable    = 0x00;
    inline constexpr u8 group_dqa          = 0x05;
    inline constexpr u8 hcmd_scd_queue_cfg = 0x1d;
    inline constexpr u8 hcmd_mac_context   = 0x28;

    inline constexpr usz tx_ant_cmd_bytes        = 4;
    inline constexpr usz phy_cfg_cmd_bytes       = 12;
    inline constexpr usz mcc_update_cmd_bytes    = 28;
    inline constexpr usz dqa_enable_cmd_bytes    = 4;
    inline constexpr usz scd_queue_cfg_cmd_bytes = 12;

    /// struct iwl_tx_ant_cfg_cmd: the valid antenna bitmap.
    void build_tx_ant_cmd(u32 valid, u8 out[tx_ant_cmd_bytes]);

    /// struct iwl_phy_cfg_cmd_v1: phy config plus calibration triggers.
    void build_phy_cfg_cmd(u32 phy_cfg, u32 flow_trigger, u32 event_trigger,
                           u8 out[phy_cfg_cmd_bytes]);

    /// struct iwl_mcc_update_cmd: regulatory update with no channel list.
    void build_mcc_update_cmd(u16 mcc, u8 source_id, u32 key,
                              u8 out[mcc_update_cmd_bytes]);

    /// struct iwl_dqa_enable_cmd: which queue carries host commands.
    void build_dqa_enable_cmd(u32 command_queue, u8 out[dqa_enable_cmd_bytes]);

    /// struct iwl_scd_txq_cfg_cmd: configure one scheduler TX queue.
    void build_scd_queue_cfg_cmd(u8 token, u8 sta_id, u8 tid, u8 scd_queue, u8 action,
                                 u8 aggregate, u8 tx_fifo, u8 window, u16 ssn,
                                 u8 out[scd_queue_cfg_cmd_bytes]);
} // namespace astia::intel8265
