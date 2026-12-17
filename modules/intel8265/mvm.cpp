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
} // namespace astia::intel8265
