#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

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
    inline constexpr u8 hcmd_calib_phy_db  = 0x6b;
    inline constexpr u8 hcmd_bt_config     = 0x9b;
    inline constexpr u8 hcmd_dqa_enable    = 0x00;
    inline constexpr u8 group_dqa          = 0x05;
    inline constexpr u8 hcmd_scd_queue_cfg = 0x1d;
    inline constexpr u8 hcmd_mac_context   = 0x28;
    inline constexpr u8 hcmd_sf_cfg        = 0xd1;
    inline constexpr u8 hcmd_add_sta       = 0x18;
    inline constexpr u8 hcmd_temp          = 0x04;
    inline constexpr u8 hcmd_ctdp          = 0x03;
    inline constexpr u8 hcmd_ltr           = 0xee;
    inline constexpr u8 hcmd_power_table   = 0x77;
    inline constexpr u8 hcmd_scan_cfg      = 0x0c;
    inline constexpr u8 hcmd_leds          = 0x48;
    inline constexpr u8 hcmd_beacon_filter = 0xd2;
    inline constexpr u8 hcmd_echo          = 0x03;
    inline constexpr u8 group_phy_ops      = 0x04;

    inline constexpr usz phy_db_header_bytes = 4;

    inline constexpr usz sf_cfg_cmd_bytes = 92;

    /// Smart-fifo configuration captured from iwlwifi on the same 8265.
    span<const u8> default_sf_cfg();

    inline constexpr usz tx_ant_cmd_bytes        = 4;
    inline constexpr usz phy_cfg_cmd_bytes       = 12;
    inline constexpr usz mcc_update_cmd_bytes    = 28;
    inline constexpr usz dqa_enable_cmd_bytes    = 4;
    inline constexpr usz scd_queue_cfg_cmd_bytes = 12;
    inline constexpr usz paging_block_cmd_bytes  = 144;
    inline constexpr usz paging_block_max        = 33;
    inline constexpr usz bt_config_cmd_bytes     = 8;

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

    /// struct iwl_fw_paging_cmd: paging layout handed to the FW.
    void build_paging_block_cmd(u32 flags, u32 block_size, u32 block_num,
                                const u32* addresses, usz count,
                                u8 out[paging_block_cmd_bytes]);

    /// struct iwl_bt_coex_cmd: BT coexistence configuration.
    void build_bt_config_cmd(u32 mode, u32 enabled_modules, u8 out[bt_config_cmd_bytes]);

    /// Kinds of RX notification the bring-up path cares about.
    enum class mvm_notification : u8 {
        other,
        alive,
        error,
        echo,
        init_complete,
    };

    /// Classify a received RX packet by its command id and group.
    mvm_notification classify_notification(u8 cmd, u8 group);

    /// struct iwl_phy_db_cmd: section type plus opaque calibration data.
    bool build_phy_db_cmd(u16 type, span<const u8> data, u8* out, usz capacity,
                          usz& length);

    inline constexpr usz phy_db_section_max = 6;
    inline constexpr usz nvm_section_max    = 8;

    struct phy_db_section {
        u16            type = 0;
        span<const u8> data;
    };

    struct nvm_section {
        u16            type = 0;
        span<const u8> data;
    };

    /*
     * Calibration hand-off, as iwlwifi does it on the 8265:
     *
     * The init image is booted first and produces:
     *  - NVM data (NVM_ACCESS_CMD reads): antenna masks, SKU/regulatory data,
     *    the PHY configuration value and the MAC address.
     *  - PHY DB sections (CALIB_RES_NOTIF_PHY_DB): calibration results the
     *    runtime image re-uploads with PHY_DB_CMD.
     *  - The default calibration triggers from the firmware's DEF_CALIB TLV.
     *
     * The runtime image then consumes:
     *  - PHY_CONFIGURATION_CMD(phy_cfg, flow_trigger, event_trigger).
     *  - PHY_DB_CMD(type, data) for each collected section.
     *  - MAC_CONTEXT/ADD_STA built from the NVM data.
     *
     * On this 8265 the warm restart between the two images is parked (the CPU
     * never leaves reset after it), so the hand-off has to run across two
     * cold boots: collect in the init boot, persist, then feed the runtime
     * boot.  The driver's replay_with_engine switch drives mvm_boot_sequence()
     * through mvm_init_engine and stays off until the command queue can drain
     * the sequence; the interface sequence beyond it is captured but not yet
     * replayed.
     *
     * State: the runtime image boots cold and the FW answers TX_ANT,
     * PHY_CONFIGURATION and MCC_UPDATE host commands.
     *
     * Remaining hardware blockers:
     *  - the SCD command queue stops after at most two fetched TFDs.  The
     *    FW's last handled command is PHY_CONFIGURATION with no error
     *    recorded, every comparable register matches a healthy iwlwifi run,
     *    and a full queue restart does not revive it;
     *  - a warm restart of a running uCode never releases the CPU again, so
     *    init and runtime cannot be chained in one boot (parked);
     *  - PCIe FLR is not advertised, and iwlwifi register ground truth needs
     *    root on the host.
     */

    /// Data the init image produces and the runtime image consumes: NVM-derived
    /// antenna/PHY values, the calibration triggers, and the PHY DB sections the
    /// init image reports through CALIB_RES_NOTIF_PHY_DB.
    struct mvm_calibration {
        u32            phy_cfg          = 0;
        u32            calib_flow       = 0;
        u32            calib_event      = 0;
        u32            antenna_valid_tx = 0;
        u32            antenna_valid_rx = 0;
        nvm_section    nvm[nvm_section_max];
        usz            nvm_count = 0;
        phy_db_section sections[phy_db_section_max];
        usz            section_count = 0;
    };

    /// Append one NVM section; false when the calibration is full.
    bool calibration_add_nvm(mvm_calibration& calibration, u16 type, span<const u8> data);

    /// Append one PHY DB section; false when the calibration is full.
    bool calibration_add_phy_db(mvm_calibration& calibration, u16 type,
                                span<const u8> data);

    /// True when the calibration carries what the runtime init needs.
    bool calibration_complete(const mvm_calibration& calibration);

    /// Serialize the calibration into a flat buffer so it can survive the
    /// second cold boot.  The OS keeps it either in kernel memory across a
    /// device re-bind (the driver instance survives unbind) or on disk (for
    /// example a file on the ESP) and restores it after the reboot.
    bool calibration_stash(const mvm_calibration& calibration, u8* out, usz capacity,
                           usz& length);

    /// Parse a stashed calibration.  Section spans point into `data`, which
    /// must outlive the calibration.
    bool calibration_restore(span<const u8> data, mvm_calibration& calibration);

    inline constexpr usz calibration_storage_bytes = 64 * 1024;

    /// Gathers the init image's NVM and PHY DB replies into a calibration
    /// that can be stashed for the runtime boot.
    class calibration_collector {
        public:
        /// Store one NVM_ACCESS reply for `section`.
        bool on_nvm_response(u16 section, span<const u8> payload);

        /// Store one RX notification; true when it was calibration data.
        bool on_notification(u8 cmd, u8 group, span<const u8> payload);

        const mvm_calibration& calibration() const {
            return _calibration;
        }

        /// Serialize the collected data for the second cold boot.
        bool stash(u8* out, usz capacity, usz& length) const;

        private:
        bool store(span<const u8> data, span<const u8>& stored);

        mvm_calibration _calibration;
        u8              _storage[calibration_storage_bytes];
        usz             _used = 0;
    };

    /// One CALIB_RES_NOTIF_PHY_DB payload.
    struct phy_db_notification {
        u16            type = 0;
        span<const u8> data;
    };

    /// Decode struct iwl_calib_res_notif_phy_db.
    bool parse_phy_db_notification(span<const u8> payload, phy_db_notification& out);

    /// Decode and append one PHY DB calibration notification.
    bool calibration_collect_phy_db(mvm_calibration& calibration, span<const u8> payload);

    /// One NVM_ACCESS reply.
    struct nvm_access_response {
        u16            offset       = 0;
        u16            returned     = 0;
        u16            section_size = 0;
        u16            status       = 0;
        span<const u8> data;
    };

    /// Decode an NVM_ACCESS reply payload with bounds checks.
    bool parse_nvm_access_response(span<const u8> payload, nvm_access_response& out);

    /// Build a PHY_CONFIGURATION payload from the calibration data.
    void build_phy_config_from_calibration(const mvm_calibration& calibration,
                                           u8                     out[phy_cfg_cmd_bytes]);

    /// Identifies one occurrence in the captured sequences, so commands
    /// that repeat with different payloads can be told apart.
    enum class mvm_step_id : u8 {
        none,
        leds_off,
        leds_on,
        mcc_zz,
        mcc_world,
        add_sta,
    };

    /// One host command in the order iwlwifi sends it.
    struct mvm_command_desc {
        u8          cmd;
        u8          group;
        const char* name;
        mvm_step_id id = mvm_step_id::none;
    };

    /// Commands sent while the runtime image starts (after ALIVE).
    span<const mvm_command_desc> mvm_boot_sequence();

    /// Commands sent when the interface is started, through ADD_STA.
    span<const mvm_command_desc> mvm_interface_sequence();

    /// Fill the payload for one captured step.  False when the payload is not
    /// available (dynamic data such as MAC context or ADD_STA).  PHY DB steps
    /// take the next section from `calibration` when one is supplied, and
    /// `phy_db_index` tracks which section is next.
    bool mvm_step_payload(const mvm_command_desc& step, u8* out, usz capacity,
                          usz& length, const mvm_calibration* calibration = nullptr,
                          usz* phy_db_index = nullptr);

    /// One EDCA access category as the firmware expects it.
    struct ac_qos {
        u16 cw_min     = 0;
        u16 cw_max     = 0;
        u8  aifsn      = 0;
        u8  fifos_mask = 0;
        u16 edca_txop  = 0;
    };

    /// struct iwl_mac_ctx_cmd fields for a station interface.
    struct mac_ctx_sta {
        u32    id_and_color = 0;
        u32    action       = 0;
        u32    mac_type     = 0;
        u32    tsf_id       = 0;
        u8     node_addr[6]{};
        u8     bssid_addr[6]{};
        u32    cck_rates          = 0;
        u32    ofdm_rates         = 0;
        u32    protection_flags   = 0;
        u32    cck_short_preamble = 0;
        u32    short_slot         = 0;
        u32    filter_flags       = 0;
        u32    qos_flags          = 0;
        ac_qos ac[5];
        u32    is_assoc                 = 0;
        u32    dtim_time                = 0;
        u64    dtim_tsf                 = 0;
        u32    bi                       = 0;
        u32    reserved1                = 0;
        u32    dtim_interval            = 0;
        u32    data_policy              = 0;
        u32    listen_interval          = 0;
        u32    assoc_id                 = 0;
        u32    assoc_beacon_arrive_time = 0;
    };

    inline constexpr usz mac_ctx_cmd_bytes = 148;

    /// Serialize struct iwl_mac_ctx_cmd (API v1) with the STA union variant.
    void build_mac_ctx_sta_cmd(const mac_ctx_sta& config, u8 out[mac_ctx_cmd_bytes]);

    /// struct iwl_mvm_add_sta_cmd_v7 fields.
    struct add_sta_cmd {
        u8  add_modify     = 0;
        u8  awake_acs      = 0;
        u16 tid_disable_tx = 0;
        u32 mac_id_n_color = 0;
        u8  addr[6]{};
        u8  sta_id                  = 0;
        u8  modify_mask             = 0;
        u32 station_flags           = 0;
        u32 station_flags_msk       = 0;
        u8  add_immediate_ba_tid    = 0;
        u8  remove_immediate_ba_tid = 0;
        u16 add_immediate_ba_ssn    = 0;
        u16 sleep_tx_count          = 0;
        u16 sleep_state_flags       = 0;
        u16 assoc_id                = 0;
        u16 beamform_flags          = 0;
        u32 tfd_queue_msk           = 0;
    };

    inline constexpr usz add_sta_cmd_bytes = 44;

    /// Serialize struct iwl_mvm_add_sta_cmd_v7.
    void build_add_sta_cmd(const add_sta_cmd& config, u8 out[add_sta_cmd_bytes]);

    /// struct iwl_mvm_add_sta_cmd (API v10) fields.
    struct add_sta_cmd_v10 {
        u8  add_modify     = 0;
        u8  awake_acs      = 0;
        u16 tid_disable_tx = 0;
        u32 mac_id_n_color = 0;
        u8  addr[6]{};
        u8  sta_id                  = 0;
        u8  modify_mask             = 0;
        u32 station_flags           = 0;
        u32 station_flags_msk       = 0;
        u8  add_immediate_ba_tid    = 0;
        u8  remove_immediate_ba_tid = 0;
        u16 add_immediate_ba_ssn    = 0;
        u16 sleep_tx_count          = 0;
        u8  sleep_state_flags       = 0;
        u8  station_type            = 0;
        u16 assoc_id                = 0;
        u16 beamform_flags          = 0;
        u32 tfd_queue_msk           = 0;
        u16 rx_ba_window            = 0;
        u8  sp_length               = 0;
        u8  uapsd_acs               = 0;
    };

    inline constexpr usz add_sta_v10_cmd_bytes = 48;

    /// Serialize struct iwl_mvm_add_sta_cmd (API v10).
    void build_add_sta_cmd_v10(const add_sta_cmd_v10& config,
                               u8                     out[add_sta_v10_cmd_bytes]);

    inline constexpr usz shared_mem_txfifo_count          = 8;
    inline constexpr usz shared_mem_rxfifo_count          = 2;
    inline constexpr usz shared_mem_internal_txfifo_count = 6;
    inline constexpr usz shared_mem_cfg_bytes             = 100;

    /// struct iwl_shared_mem_cfg_v2: the firmware's memory layout.
    struct shared_mem_cfg {
        u32 shared_mem_addr  = 0;
        u32 shared_mem_size  = 0;
        u32 sample_buff_addr = 0;
        u32 sample_buff_size = 0;
        u32 txfifo_addr      = 0;
        u32 txfifo_size[shared_mem_txfifo_count]{};
        u32 rxfifo_size[shared_mem_rxfifo_count]{};
        u32 page_buff_addr       = 0;
        u32 page_buff_size       = 0;
        u32 rxfifo_addr          = 0;
        u32 internal_txfifo_addr = 0;
        u32 internal_txfifo_size[shared_mem_internal_txfifo_count]{};
    };

    /// Decode SHARED_MEM_ALLOC_API_S_VER_2.
    bool parse_shared_mem_cfg(span<const u8> payload, shared_mem_cfg& out);

    enum class mvm_engine_state : u8 { idle, running, complete, failed };

    enum class mvm_event_result : u8 { ignored, matched, error };

    /// Walks a command sequence with one outstanding command at a time.
    class mvm_init_engine {
        public:
        explicit mvm_init_engine(span<const mvm_command_desc> sequence)
            : _sequence(sequence) {}

        void start();

        /// The command to send now, or nullptr when one is outstanding or
        /// the sequence is finished.
        const mvm_command_desc* next();

        /// Feed one received packet.
        mvm_event_result on_notification(u8 cmd, u8 group);

        /// Skip the outstanding command (payload not available yet).
        void skip();

        /// The outstanding command timed out.
        void on_timeout();

        mvm_engine_state state() const {
            return _state;
        }

        usz index() const {
            return _index;
        }

        usz sent() const {
            return _sent;
        }

        usz completed() const {
            return _completed;
        }

        private:
        span<const mvm_command_desc> _sequence;
        usz                          _index     = 0;
        usz                          _sent      = 0;
        usz                          _completed = 0;
        bool                         _awaiting  = false;
        mvm_engine_state             _state     = mvm_engine_state::idle;
    };
} // namespace astia::intel8265
