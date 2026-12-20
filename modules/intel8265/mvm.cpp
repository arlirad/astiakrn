#include "mvm.hpp"

namespace astia::intel8265 {
    namespace {
        void put_le16(u8* out, u16 value) {
            out[0] = static_cast<u8>(value);
            out[1] = static_cast<u8>(value >> 8);
        }

        void put_le32(u8* out, u32 value) {
            out[0] = static_cast<u8>(value);
            out[1] = static_cast<u8>(value >> 8);
            out[2] = static_cast<u8>(value >> 16);
            out[3] = static_cast<u8>(value >> 24);
        }

        u16 get_le16(const u8* data) {
            return static_cast<u16>(data[0]) | (static_cast<u16>(data[1]) << 8);
        }

        u32 get_le32(const u8* data) {
            return static_cast<u32>(data[0]) | (static_cast<u32>(data[1]) << 8) |
                   (static_cast<u32>(data[2]) << 16) | (static_cast<u32>(data[3]) << 24);
        }

        // "MVC1" in little endian, plus the stash layout sizes.
        constexpr u32 calibration_magic          = 0x3143564d;
        constexpr u16 calibration_version        = 1;
        constexpr usz calibration_header_bytes   = 32;
        constexpr usz calibration_section_header = 4;
    } // namespace

    void build_tx_ant_cmd(u32 valid, u8 out[tx_ant_cmd_bytes]) {
        put_le32(out, valid);
    }

    void build_phy_cfg_cmd(u32 phy_cfg, u32 flow_trigger, u32 event_trigger,
                           u8 out[phy_cfg_cmd_bytes]) {
        put_le32(out, phy_cfg);
        put_le32(out + 4, flow_trigger);
        put_le32(out + 8, event_trigger);
    }

    void build_mcc_update_cmd(u16 mcc, u8 source_id, u32 key,
                              u8 out[mcc_update_cmd_bytes]) {
        put_le16(out, mcc);

        out[2] = source_id;
        out[3] = 0;

        put_le32(out + 4, key);

        for (usz index = 8; index < mcc_update_cmd_bytes; ++index) {
            out[index] = 0;
        }
    }

    void build_dqa_enable_cmd(u32 command_queue, u8 out[dqa_enable_cmd_bytes]) {
        put_le32(out, command_queue);
    }

    void build_scd_queue_cfg_cmd(u8 token, u8 sta_id, u8 tid, u8 scd_queue, u8 action,
                                 u8 aggregate, u8 tx_fifo, u8 window, u16 ssn,
                                 u8 out[scd_queue_cfg_cmd_bytes]) {
        out[0] = token;
        out[1] = sta_id;
        out[2] = tid;
        out[3] = scd_queue;
        out[4] = action;
        out[5] = aggregate;
        out[6] = tx_fifo;
        out[7] = window;

        put_le16(out + 8, ssn);
        put_le16(out + 10, 0);
    }

    void build_paging_block_cmd(u32 flags, u32 block_size, u32 block_num,
                                const u32* addresses, usz count,
                                u8 out[paging_block_cmd_bytes]) {
        put_le32(out, flags);
        put_le32(out + 4, block_size);
        put_le32(out + 8, block_num);

        for (usz index = 0; index < paging_block_max; ++index) {
            put_le32(out + 12 + index * 4,
                     index < count && addresses != nullptr ? addresses[index] : 0);
        }
    }

    void build_bt_config_cmd(u32 mode, u32 enabled_modules, u8 out[bt_config_cmd_bytes]) {
        put_le32(out, mode);
        put_le32(out + 4, enabled_modules);
    }

    mvm_notification classify_notification(u8 cmd, u8 group) {
        if (group != 0)
            return mvm_notification::other;

        switch (cmd) {
        case 0x1:
            return mvm_notification::alive;
        case 0x2:
            return mvm_notification::error;
        case 0x3:
            return mvm_notification::echo;
        case 0x4:
            return mvm_notification::init_complete;
        default:
            return mvm_notification::other;
        }
    }

    bool build_phy_db_cmd(u16 type, span<const u8> data, u8* out, usz capacity,
                          usz& length) {
        length = phy_db_header_bytes + data.size();

        if (out == nullptr || capacity < length)
            return false;

        put_le16(out, type);
        put_le16(out + 2, static_cast<u16>(data.size()));

        for (usz index = 0; index < data.size(); ++index) {
            out[phy_db_header_bytes + index] = data[index];
        }

        return true;
    }

    bool calibration_add_nvm(mvm_calibration& calibration, u16 type,
                             span<const u8> data) {
        if (calibration.nvm_count == nvm_section_max)
            return false;

        calibration.nvm[calibration.nvm_count++] = {type, data};

        return true;
    }

    bool calibration_add_phy_db(mvm_calibration& calibration, u16 type,
                                span<const u8> data) {
        if (calibration.section_count == phy_db_section_max)
            return false;

        calibration.sections[calibration.section_count++] = {type, data};

        return true;
    }

    span<const u8> default_sf_cfg() {
        static constexpr u8 payload[sf_cfg_cmd_bytes] = {
            0x03, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00,
            0x40, 0x42, 0x0f, 0x00, 0x40, 0x42, 0x0f, 0x00, 0x40, 0x42, 0x0f, 0x00,
            0x40, 0x42, 0x0f, 0x00, 0x40, 0x42, 0x0f, 0x00, 0x40, 0x42, 0x0f, 0x00,
            0x40, 0x42, 0x0f, 0x00, 0x40, 0x42, 0x0f, 0x00, 0x40, 0x42, 0x0f, 0x00,
            0x40, 0x42, 0x0f, 0x00, 0x90, 0x01, 0x00, 0x00, 0xa0, 0x00, 0x00, 0x00,
            0x90, 0x01, 0x00, 0x00, 0xa0, 0x00, 0x00, 0x00, 0x90, 0x01, 0x00, 0x00,
            0xa0, 0x00, 0x00, 0x00, 0x90, 0x01, 0x00, 0x00, 0xa0, 0x00, 0x00, 0x00,
            0x90, 0x01, 0x00, 0x00, 0xa0, 0x00, 0x00, 0x00,
        };

        return span<const u8>(payload, sf_cfg_cmd_bytes);
    }

    bool calibration_complete(const mvm_calibration& calibration) {
        return calibration.phy_cfg != 0 && calibration.section_count != 0;
    }

    bool calibration_stash(const mvm_calibration& calibration, u8* out, usz capacity,
                           usz& length) {
        if (out == nullptr || calibration.nvm_count > nvm_section_max ||
            calibration.section_count > phy_db_section_max)
            return false;

        usz needed = calibration_header_bytes;

        for (usz index = 0; index < calibration.nvm_count; ++index) {
            needed += calibration_section_header + calibration.nvm[index].data.size();
        }

        for (usz index = 0; index < calibration.section_count; ++index) {
            needed +=
                calibration_section_header + calibration.sections[index].data.size();
        }

        length = needed;

        if (capacity < needed)
            return false;

        put_le32(out, calibration_magic);
        put_le16(out + 4, calibration_version);
        put_le16(out + 6, static_cast<u16>(calibration.nvm_count));
        put_le16(out + 8, static_cast<u16>(calibration.section_count));
        put_le16(out + 10, 0);
        put_le32(out + 12, calibration.phy_cfg);
        put_le32(out + 16, calibration.calib_flow);
        put_le32(out + 20, calibration.calib_event);
        put_le32(out + 24, calibration.antenna_valid_tx);
        put_le32(out + 28, calibration.antenna_valid_rx);

        usz position = calibration_header_bytes;

        for (usz index = 0; index < calibration.nvm_count; ++index) {
            const nvm_section& section = calibration.nvm[index];

            put_le16(out + position, section.type);
            put_le16(out + position + 2, static_cast<u16>(section.data.size()));

            position += calibration_section_header;

            for (usz byte = 0; byte < section.data.size(); ++byte) {
                out[position + byte] = section.data[byte];
            }

            position += section.data.size();
        }

        for (usz index = 0; index < calibration.section_count; ++index) {
            const phy_db_section& section = calibration.sections[index];

            put_le16(out + position, section.type);
            put_le16(out + position + 2, static_cast<u16>(section.data.size()));

            position += calibration_section_header;

            for (usz byte = 0; byte < section.data.size(); ++byte) {
                out[position + byte] = section.data[byte];
            }

            position += section.data.size();
        }

        return true;
    }

    bool calibration_restore(span<const u8> data, mvm_calibration& calibration) {
        calibration = {};

        if (data.size() < calibration_header_bytes)
            return false;

        if (get_le32(data.data()) != calibration_magic ||
            get_le16(data.data() + 4) != calibration_version)
            return false;

        const u16 nvm_count     = get_le16(data.data() + 6);
        const u16 section_count = get_le16(data.data() + 8);

        if (nvm_count > nvm_section_max || section_count > phy_db_section_max)
            return false;

        calibration.phy_cfg          = get_le32(data.data() + 12);
        calibration.calib_flow       = get_le32(data.data() + 16);
        calibration.calib_event      = get_le32(data.data() + 20);
        calibration.antenna_valid_tx = get_le32(data.data() + 24);
        calibration.antenna_valid_rx = get_le32(data.data() + 28);

        usz position = calibration_header_bytes;

        for (usz index = 0; index < nvm_count; ++index) {
            if (data.size() - position < calibration_section_header)
                return false;

            const u16 type = get_le16(data.data() + position);
            const u16 size = get_le16(data.data() + position + 2);

            position += calibration_section_header;

            if (data.size() - position < size)
                return false;

            calibration.nvm[index] = {type, span<const u8>(data.data() + position, size)};

            position += size;
        }

        calibration.nvm_count = nvm_count;

        for (usz index = 0; index < section_count; ++index) {
            if (data.size() - position < calibration_section_header)
                return false;

            const u16 type = get_le16(data.data() + position);
            const u16 size = get_le16(data.data() + position + 2);

            position += calibration_section_header;

            if (data.size() - position < size)
                return false;

            calibration.sections[index] = {type,
                                           span<const u8>(data.data() + position, size)};

            position += size;
        }

        calibration.section_count = section_count;

        return true;
    }

    bool parse_phy_db_notification(span<const u8> payload, phy_db_notification& out) {
        out = {};

        if (payload.size() < 4)
            return false;

        const u16 type   = get_le16(payload.data());
        const u16 length = get_le16(payload.data() + 2);

        if (payload.size() - 4 < length)
            return false;

        out.type = type;
        out.data = span<const u8>(payload.data() + 4, length);

        return true;
    }

    bool calibration_collect_phy_db(mvm_calibration& calibration,
                                    span<const u8>   payload) {
        phy_db_notification notification;

        if (!parse_phy_db_notification(payload, notification))
            return false;

        return calibration_add_phy_db(calibration, notification.type, notification.data);
    }

    bool parse_nvm_access_response(span<const u8> payload, nvm_access_response& out) {
        out = {};

        if (payload.size() < 8)
            return false;

        out.offset       = get_le16(payload.data());
        out.returned     = get_le16(payload.data() + 2);
        out.section_size = get_le16(payload.data() + 4);
        out.status       = get_le16(payload.data() + 6);
        out.data         = span<const u8>(payload.data() + 8, payload.size() - 8);

        return out.returned <= out.data.size();
    }

    bool calibration_collector::store(span<const u8> data, span<const u8>& stored) {
        if (data.size() > calibration_storage_bytes - _used)
            return false;

        for (usz index = 0; index < data.size(); ++index) {
            _storage[_used + index] = data[index];
        }

        stored = span<const u8>(_storage + _used, data.size());
        _used += data.size();

        return true;
    }

    bool calibration_collector::on_nvm_response(u16 section, span<const u8> payload) {
        nvm_access_response response;

        if (!parse_nvm_access_response(payload, response))
            return false;

        if (response.status != 0)
            return true;

        span<const u8> stored;

        if (!store(response.data, stored))
            return false;

        return calibration_add_nvm(_calibration, section, stored);
    }

    bool calibration_collector::on_notification(u8 cmd, u8 group,
                                                span<const u8> payload) {
        if (cmd != hcmd_calib_phy_db || group != 0)
            return false;

        phy_db_notification notification;

        if (!parse_phy_db_notification(payload, notification))
            return false;

        span<const u8> stored;

        if (!store(notification.data, stored))
            return false;

        return calibration_add_phy_db(_calibration, notification.type, stored);
    }

    bool calibration_collector::stash(u8* out, usz capacity, usz& length) const {
        return calibration_stash(_calibration, out, capacity, length);
    }

    void build_phy_config_from_calibration(const mvm_calibration& calibration,
                                           u8 out[phy_cfg_cmd_bytes]) {
        build_phy_cfg_cmd(calibration.phy_cfg, calibration.calib_flow,
                          calibration.calib_event, out);
    }

    void build_mac_ctx_sta_cmd(const mac_ctx_sta& config, u8 out[mac_ctx_cmd_bytes]) {
        usz position = 0;

        put_le32(out + position, config.id_and_color);

        position += 4;

        put_le32(out + position, config.action);

        position += 4;

        put_le32(out + position, config.mac_type);

        position += 4;

        put_le32(out + position, config.tsf_id);

        position += 4;

        for (usz index = 0; index < 6; ++index) {
            out[position + index] = config.node_addr[index];
        }

        position += 6;

        put_le16(out + position, 0);

        position += 2;

        for (usz index = 0; index < 6; ++index) {
            out[position + index] = config.bssid_addr[index];
        }

        position += 6;

        put_le16(out + position, 0);

        position += 2;

        const u32 common[] = {config.cck_rates,        config.ofdm_rates,
                              config.protection_flags, config.cck_short_preamble,
                              config.short_slot,       config.filter_flags,
                              config.qos_flags};

        for (u32 value : common) {
            put_le32(out + position, value);

            position += 4;
        }

        for (const ac_qos& ac : config.ac) {
            put_le16(out + position, ac.cw_min);

            position += 2;

            put_le16(out + position, ac.cw_max);

            position += 2;
            out[position++] = ac.aifsn;
            out[position++] = ac.fifos_mask;

            put_le16(out + position, ac.edca_txop);

            position += 2;
        }

        const u32 station[] = {config.is_assoc,
                               config.dtim_time,
                               static_cast<u32>(config.dtim_tsf),
                               static_cast<u32>(config.dtim_tsf >> 32),
                               config.bi,
                               config.reserved1,
                               config.dtim_interval,
                               config.data_policy,
                               config.listen_interval,
                               config.assoc_id,
                               config.assoc_beacon_arrive_time};

        for (u32 value : station) {
            put_le32(out + position, value);

            position += 4;
        }

        // The union is sized for the largest variant; pad the STA one.
        while (position < mac_ctx_cmd_bytes) {
            out[position++] = 0;
        }
    }

    void build_add_sta_cmd(const add_sta_cmd& config, u8 out[add_sta_cmd_bytes]) {
        usz position = 0;

        out[position++] = config.add_modify;
        out[position++] = config.awake_acs;

        put_le16(out + position, config.tid_disable_tx);

        position += 2;

        put_le32(out + position, config.mac_id_n_color);

        position += 4;

        for (usz index = 0; index < 6; ++index) {
            out[position + index] = config.addr[index];
        }

        position += 6;

        put_le16(out + position, 0);

        position += 2;

        out[position++] = config.sta_id;
        out[position++] = config.modify_mask;

        put_le16(out + position, 0);

        position += 2;

        put_le32(out + position, config.station_flags);

        position += 4;

        put_le32(out + position, config.station_flags_msk);

        position += 4;

        out[position++] = config.add_immediate_ba_tid;
        out[position++] = config.remove_immediate_ba_tid;

        put_le16(out + position, config.add_immediate_ba_ssn);

        position += 2;

        put_le16(out + position, config.sleep_tx_count);

        position += 2;

        put_le16(out + position, config.sleep_state_flags);

        position += 2;

        put_le16(out + position, config.assoc_id);

        position += 2;

        put_le16(out + position, config.beamform_flags);

        position += 2;

        put_le32(out + position, config.tfd_queue_msk);
    }

    void build_add_sta_cmd_v10(const add_sta_cmd_v10& config,
                               u8                     out[add_sta_v10_cmd_bytes]) {
        usz position = 0;

        out[position++] = config.add_modify;
        out[position++] = config.awake_acs;

        put_le16(out + position, config.tid_disable_tx);

        position += 2;

        put_le32(out + position, config.mac_id_n_color);

        position += 4;

        for (usz index = 0; index < 6; ++index) {
            out[position + index] = config.addr[index];
        }

        position += 6;

        put_le16(out + position, 0);

        position += 2;

        out[position++] = config.sta_id;
        out[position++] = config.modify_mask;

        put_le16(out + position, 0);

        position += 2;

        put_le32(out + position, config.station_flags);

        position += 4;

        put_le32(out + position, config.station_flags_msk);

        position += 4;

        out[position++] = config.add_immediate_ba_tid;
        out[position++] = config.remove_immediate_ba_tid;

        put_le16(out + position, config.add_immediate_ba_ssn);

        position += 2;

        put_le16(out + position, config.sleep_tx_count);

        position += 2;

        out[position++] = config.sleep_state_flags;
        out[position++] = config.station_type;

        put_le16(out + position, config.assoc_id);

        position += 2;

        put_le16(out + position, config.beamform_flags);

        position += 2;

        put_le32(out + position, config.tfd_queue_msk);

        position += 4;

        put_le16(out + position, config.rx_ba_window);

        position += 2;
        out[position++] = config.sp_length;
        out[position++] = config.uapsd_acs;
    }

    span<const mvm_command_desc> mvm_boot_sequence() {
        static constexpr mvm_command_desc sequence[] = {
            {hcmd_tx_ant, 0x1, "TX_ANT"},
            {hcmd_phy_cfg, 0x1, "PHY_CONFIGURATION"},
            {hcmd_mcc_update, 0x1, "MCC_UPDATE"},
        };

        return span<const mvm_command_desc>(sequence,
                                            sizeof sequence / sizeof sequence[0]);
    }

    span<const mvm_command_desc> mvm_interface_sequence() {
        static constexpr mvm_command_desc sequence[] = {
            {hcmd_tx_ant, 0x1, "TX_ANT"},
            {hcmd_phy_cfg, 0x1, "PHY_CONFIGURATION"},
            {hcmd_paging_block, 0x1, "FW_PAGING_BLOCK"},
            {hcmd_shared_mem, group_shared_mem, "SHARED_MEM_CFG"},
            {hcmd_sf_cfg, 0x1, "REPLY_SF_CFG"},
            {hcmd_tx_ant, 0x1, "TX_ANT"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_db, 0x1, "PHY_DB"},
            {hcmd_phy_cfg, 0x1, "PHY_CONFIGURATION"},
            {hcmd_bt_config, 0x1, "BT_CONFIG"},
            {hcmd_dqa_enable, group_dqa, "DQA_ENABLE"},
            {hcmd_scd_queue_cfg, 0x1, "SCD_QUEUE_CFG"},
            {hcmd_add_sta, 0x1, "ADD_STA", mvm_step_id::add_sta},
            {hcmd_temp, group_phy_ops, "TEMP_REPORTING_THRESHOLDS"},
            {hcmd_ctdp, group_phy_ops, "CTDP_CONFIG"},
            {hcmd_ltr, 0x1, "LTR_CONFIG"},
            {hcmd_power_table, 0x1, "POWER_TABLE"},
            {hcmd_mcc_update, 0x1, "MCC_UPDATE", mvm_step_id::mcc_zz},
            {hcmd_mcc_update, 0x1, "MCC_UPDATE", mvm_step_id::mcc_world},
            {hcmd_scan_cfg, 0x1, "SCAN_CFG"},
            {hcmd_leds, 0x1, "LEDS", mvm_step_id::leds_off},
            {hcmd_leds, 0x1, "LEDS", mvm_step_id::leds_on},
            {hcmd_mac_context, 0x1, "MAC_CONTEXT"},
            {hcmd_beacon_filter, 0x1, "BEACON_FILTERING"},
            {hcmd_mac_context, 0x1, "MAC_CONTEXT"},
            {hcmd_mac_context, 0x1, "MAC_CONTEXT"},
            {hcmd_echo, 0x1, "ECHO"},
        };

        return span<const mvm_command_desc>(sequence,
                                            sizeof sequence / sizeof sequence[0]);
    }

    namespace {
        span<const u8> captured_payload(u8 cmd, u8 group) {
            static constexpr u8 temp[20]     = {};
            static constexpr u8 ctdp[12]     = {0x01, 0x00, 0x00, 0x00, 0xae, 0x15,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
            static constexpr u8 ltr[32]      = {0x01, 0x00, 0x00, 0x00};
            static constexpr u8 power[4]     = {0x01, 0x00, 0x00, 0x00};
            static constexpr u8 scan_cfg[88] = {
                0x09, 0xef, 0x02, 0xcc, 0x03, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00,
                0x00, 0xff, 0x0f, 0xff, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x0a, 0x6e, 0x2c, 0x5a, 0xf8, 0x34, 0x41, 0x26, 0x4a,
                0x58, 0x01, 0x0f, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x24, 0x28, 0x2c, 0x30, 0x34,
                0x38, 0x3c, 0x40, 0x44, 0x48, 0x4c, 0x50, 0x54, 0x58, 0x5c, 0x60,
                0x64, 0x68, 0x6c, 0x70, 0x74, 0x78, 0x7c, 0x80, 0x84, 0x88, 0x8c,
                0x90, 0x95, 0x99, 0x9d, 0xa1, 0xa5, 0xa9, 0xad, 0xb1, 0xb5, 0x00,
            };
            static constexpr u8 beacon[44] = {};

            if (cmd == hcmd_temp && group == group_phy_ops)
                return span<const u8>(temp, sizeof temp);

            if (cmd == hcmd_ctdp && group == group_phy_ops)
                return span<const u8>(ctdp, sizeof ctdp);

            if (cmd == hcmd_ltr && group == 0x1)
                return span<const u8>(ltr, sizeof ltr);

            if (cmd == hcmd_power_table && group == 0x1)
                return span<const u8>(power, sizeof power);

            if (cmd == hcmd_scan_cfg && group == 0x1)
                return span<const u8>(scan_cfg, sizeof scan_cfg);

            if (cmd == hcmd_beacon_filter && group == 0x1)
                return span<const u8>(beacon, sizeof beacon);

            return {};
        }
    } // namespace

    namespace {
        constexpr u8 mcc_zz_payload[28]    = {0x5a, 0x5a, 0x10, 0x00};
        constexpr u8 mcc_world_payload[28] = {0x30, 0x30, 0x07, 0x00};

        bool copy_payload(span<const u8> payload, u8* out, usz capacity, usz& length) {
            if (payload.size() > capacity)
                return false;

            for (usz index = 0; index < payload.size(); ++index) {
                out[index] = payload[index];
            }

            length = payload.size();

            return true;
        }
    } // namespace

    bool parse_shared_mem_cfg(span<const u8> payload, shared_mem_cfg& out) {
        out = {};

        if (payload.size() < shared_mem_cfg_bytes)
            return false;

        usz position = 0;

        out.shared_mem_addr = get_le32(payload.data() + position);
        position += 4;
        out.shared_mem_size = get_le32(payload.data() + position);
        position += 4;
        out.sample_buff_addr = get_le32(payload.data() + position);
        position += 4;
        out.sample_buff_size = get_le32(payload.data() + position);
        position += 4;
        out.txfifo_addr = get_le32(payload.data() + position);
        position += 4;

        for (usz index = 0; index < shared_mem_txfifo_count; ++index) {
            out.txfifo_size[index] = get_le32(payload.data() + position);
            position += 4;
        }

        for (usz index = 0; index < shared_mem_rxfifo_count; ++index) {
            out.rxfifo_size[index] = get_le32(payload.data() + position);
            position += 4;
        }

        out.page_buff_addr = get_le32(payload.data() + position);
        position += 4;
        out.page_buff_size = get_le32(payload.data() + position);
        position += 4;
        out.rxfifo_addr = get_le32(payload.data() + position);
        position += 4;
        out.internal_txfifo_addr = get_le32(payload.data() + position);
        position += 4;

        for (usz index = 0; index < shared_mem_internal_txfifo_count; ++index) {
            out.internal_txfifo_size[index] = get_le32(payload.data() + position);
            position += 4;
        }

        return true;
    }

    bool mvm_step_payload(const mvm_command_desc& step, u8* out, usz capacity,
                          usz& length, const mvm_calibration* calibration,
                          usz* phy_db_index) {
        length = 0;

        if (out == nullptr)
            return false;

        if (step.cmd == hcmd_phy_db && calibration != nullptr &&
            phy_db_index != nullptr && *phy_db_index < calibration->section_count) {
            const phy_db_section& section = calibration->sections[(*phy_db_index)++];

            return build_phy_db_cmd(section.type, section.data, out, capacity, length);
        }

        if (step.cmd == hcmd_shared_mem && step.group == group_shared_mem)
            return true;

        static constexpr u8 leds_off[4] = {0x00, 0x00, 0x00, 0x00};
        static constexpr u8 leds_on[4]  = {0x01, 0x00, 0x00, 0x00};
        static constexpr u8 add_sta[48] = {
            0x00, 0x00, 0xff, 0xff, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04,
            0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        };

        switch (step.id) {
        case mvm_step_id::leds_off:
            return copy_payload(span<const u8>(leds_off, sizeof leds_off), out, capacity,
                                length);
        case mvm_step_id::leds_on:
            return copy_payload(span<const u8>(leds_on, sizeof leds_on), out, capacity,
                                length);
        case mvm_step_id::mcc_zz:
            return copy_payload(span<const u8>(mcc_zz_payload, sizeof mcc_zz_payload),
                                out, capacity, length);
        case mvm_step_id::mcc_world:
            return copy_payload(
                span<const u8>(mcc_world_payload, sizeof mcc_world_payload), out,
                capacity, length);
        case mvm_step_id::add_sta:
            return copy_payload(span<const u8>(add_sta, sizeof add_sta), out, capacity,
                                length);
        case mvm_step_id::none:
            break;
        }

        if (step.cmd == hcmd_echo && step.group == 0x1)
            return true;

        if (step.cmd == hcmd_tx_ant && step.group == 0x1) {
            if (capacity < tx_ant_cmd_bytes)
                return false;

            build_tx_ant_cmd(3, out);

            length = tx_ant_cmd_bytes;

            return true;
        }

        if (step.cmd == hcmd_phy_cfg && step.group == 0x1) {
            if (capacity < phy_cfg_cmd_bytes)
                return false;

            build_phy_cfg_cmd(0x330018, 0x88e10db, 0xb02909b, out);

            length = phy_cfg_cmd_bytes;

            return true;
        }

        if (step.cmd == hcmd_mcc_update && step.group == 0x1) {
            if (capacity < mcc_update_cmd_bytes)
                return false;

            build_mcc_update_cmd(0x5a5a, 0x10, 0, out);

            length = mcc_update_cmd_bytes;

            return true;
        }

        if (step.cmd == hcmd_sf_cfg && step.group == 0x1) {
            const span<const u8> payload = default_sf_cfg();

            if (capacity < payload.size())
                return false;

            for (usz index = 0; index < payload.size(); ++index) {
                out[index] = payload[index];
            }

            length = payload.size();

            return true;
        }

        if (step.cmd == hcmd_bt_config && step.group == 0x1) {
            if (capacity < bt_config_cmd_bytes)
                return false;

            build_bt_config_cmd(1, 0x15, out);

            length = bt_config_cmd_bytes;

            return true;
        }

        if (step.cmd == hcmd_dqa_enable && step.group == group_dqa) {
            if (capacity < dqa_enable_cmd_bytes)
                return false;

            build_dqa_enable_cmd(0, out);

            length = dqa_enable_cmd_bytes;

            return true;
        }

        {
            const span<const u8> payload = captured_payload(step.cmd, step.group);

            if (payload.size() != 0) {
                if (capacity < payload.size())
                    return false;

                for (usz index = 0; index < payload.size(); ++index) {
                    out[index] = payload[index];
                }

                length = payload.size();

                return true;
            }
        }

        if (step.cmd == hcmd_scd_queue_cfg && step.group == 0x1) {
            if (capacity < scd_queue_cfg_cmd_bytes)
                return false;

            build_scd_queue_cfg_cmd(0, 1, 8, 1, 1, 0, 5, 0x40, 0, out);

            length = scd_queue_cfg_cmd_bytes;

            return true;
        }

        return false;
    }

    void mvm_init_engine::start() {
        _index     = 0;
        _sent      = 0;
        _completed = 0;
        _awaiting  = false;
        _state     = _sequence.size() == 0 ? mvm_engine_state::complete
                                           : mvm_engine_state::running;
    }

    const mvm_command_desc* mvm_init_engine::next() {
        if (_state != mvm_engine_state::running || _awaiting ||
            _index >= _sequence.size())
            return nullptr;

        _awaiting = true;

        ++_sent;

        return &_sequence[_index];
    }

    mvm_event_result mvm_init_engine::on_notification(u8 cmd, u8 group) {
        if (_state != mvm_engine_state::running || !_awaiting)
            return mvm_event_result::ignored;

        const mvm_command_desc& expected = _sequence[_index];

        if (cmd == expected.cmd && group == expected.group) {
            _awaiting = false;

            ++_index;
            ++_completed;

            _state = _index >= _sequence.size() ? mvm_engine_state::complete
                                                : mvm_engine_state::running;

            return mvm_event_result::matched;
        }

        if (classify_notification(cmd, group) == mvm_notification::error) {
            _awaiting = false;
            _state    = mvm_engine_state::failed;

            return mvm_event_result::error;
        }

        return mvm_event_result::ignored;
    }

    void mvm_init_engine::skip() {
        if (_state != mvm_engine_state::running || !_awaiting)
            return;

        _awaiting = false;

        ++_index;

        _state = _index >= _sequence.size() ? mvm_engine_state::complete
                                            : mvm_engine_state::running;
    }

    void mvm_init_engine::on_timeout() {
        if (_state == mvm_engine_state::running && _awaiting) {
            _awaiting = false;
            _state    = mvm_engine_state::failed;
        }
    }
} // namespace astia::intel8265
