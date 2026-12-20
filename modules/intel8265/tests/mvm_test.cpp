#include "mvm.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u32;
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
    u8 command[256];

    build_tx_ant_cmd(3, command);

    const u8 expected_ant[] = {0x03, 0x00, 0x00, 0x00};

    check(equals(command, expected_ant, sizeof expected_ant), "TX antenna payload");

    // Values captured from a working iwlwifi run on the same 8265.
    build_phy_cfg_cmd(0x330018, 0x88e10db, 0xb02909b, command);

    const u8 expected_phy[] = {0x18, 0x00, 0x33, 0x00, 0xdb, 0x10,
                               0x8e, 0x08, 0x9b, 0x90, 0x02, 0x0b};

    check(equals(command, expected_phy, sizeof expected_phy), "PHY config payload");

    build_mcc_update_cmd(0x5a5a, 0x10, 0, command);

    check(command[0] == 0x5a && command[1] == 0x5a, "MCC country code is little endian");
    check(command[2] == 0x10, "MCC source id");
    check(command[3] == 0, "MCC reserved byte");
    check(command[4] == 0 && command[5] == 0 && command[6] == 0 && command[7] == 0,
          "MCC key is little endian");

    for (usz index = 8; index < mcc_update_cmd_bytes; ++index) {
        check(command[index] == 0, "MCC reserved tail is zero");
    }

    build_dqa_enable_cmd(0, command);
    check(command[0] == 0 && command[1] == 0 && command[2] == 0 && command[3] == 0,
          "DQA enable names the command queue");

    build_scd_queue_cfg_cmd(0x7, 0x2, 0x3, 0x9, 0x1, 0x0, 0x7, 0x40, 0x1234, command);
    check(command[0] == 0x7 && command[1] == 0x2 && command[2] == 0x3 &&
              command[3] == 0x9,
          "SCD queue cfg ids");
    check(command[4] == 0x1 && command[5] == 0x0 && command[6] == 0x7 &&
              command[7] == 0x40,
          "SCD queue cfg action and fifo");
    check(command[8] == 0x34 && command[9] == 0x12, "SCD queue cfg ssn is little endian");
    check(command[10] == 0 && command[11] == 0, "SCD queue cfg reserved is zero");

    const u32 paging_addresses[] = {0x11223344, 0x55667788};

    build_paging_block_cmd(0x1, 0x8, 0x2, paging_addresses, 2, command);
    check(command[0] == 1 && command[4] == 8 && command[8] == 2, "paging header");
    check(command[12] == 0x44 && command[13] == 0x33 && command[14] == 0x22 &&
              command[15] == 0x11,
          "paging address zero is little endian");
    check(command[16] == 0x88 && command[17] == 0x77, "paging address one");
    check(command[20] == 0, "unused paging addresses are zero");

    build_bt_config_cmd(1, 0x11, command);
    check(command[0] == 1 && command[4] == 0x11, "BT config payload");

    check(classify_notification(0x1, 0) == mvm_notification::alive,
          "alive is classified");
    check(classify_notification(0x2, 0) == mvm_notification::error,
          "error is classified");
    check(classify_notification(0x4, 0) == mvm_notification::init_complete,
          "init complete is classified");
    check(classify_notification(0x1, 2) == mvm_notification::other,
          "grouped packets are other");

    const u8 phy_data[] = {0xaa, 0xbb, 0xcc};
    usz      phy_length = 0;

    check(build_phy_db_cmd(0x2, span<const u8>(phy_data, sizeof phy_data), command,
                           sizeof command, phy_length),
          "PHY DB payload builds");
    check(phy_length == 7, "PHY DB length is header plus data");
    check(command[0] == 0x2 && command[1] == 0x0, "PHY DB type is little endian");
    check(command[2] == 0x3 && command[3] == 0x0, "PHY DB data length");
    check(command[4] == 0xaa && command[6] == 0xcc, "PHY DB data follows the header");
    check(!build_phy_db_cmd(0x2, span<const u8>(phy_data, sizeof phy_data), command, 6,
                            phy_length),
          "PHY DB payload respects capacity");

    const span<const mvm_command_desc> boot = mvm_boot_sequence();

    check(boot.size() == 3, "boot sequence has three commands");
    check(boot[0].cmd == hcmd_tx_ant && boot[0].group == 1, "boot starts with TX_ANT");
    check(boot[2].cmd == hcmd_mcc_update, "boot ends with MCC_UPDATE");

    const span<const mvm_command_desc> iface = mvm_interface_sequence();

    check(iface.size() == 42, "interface sequence matches the capture");
    check(iface[3].cmd == hcmd_shared_mem && iface[3].group == group_shared_mem,
          "shared mem config uses the system group");
    check(iface[25].cmd == hcmd_dqa_enable && iface[25].group == group_dqa,
          "DQA enable uses its own group");
    check(iface[27].cmd == hcmd_add_sta, "ADD_STA follows SCD_QUEUE_CFG");
    check(iface[41].cmd == hcmd_echo, "interface sequence ends at ECHO");

    mvm_init_engine engine(mvm_boot_sequence());

    check(engine.state() == mvm_engine_state::idle, "engine starts idle");
    check(engine.next() == nullptr, "no command before start");

    engine.start();
    check(engine.state() == mvm_engine_state::running, "engine starts running");

    const mvm_command_desc* step = engine.next();

    check(step != nullptr && step->cmd == hcmd_tx_ant, "first command is TX_ANT");
    check(engine.next() == nullptr, "one command outstanding at a time");
    check(engine.on_notification(0x99, 0x1) == mvm_event_result::ignored,
          "unrelated packet is ignored");
    check(engine.on_notification(hcmd_tx_ant, 0x1) == mvm_event_result::matched,
          "TX_ANT reply matches");
    check(engine.completed() == 1, "one command completed");

    step = engine.next();

    check(step != nullptr && step->cmd == hcmd_phy_cfg, "second command is PHY");
    check(engine.on_notification(0x2, 0x0) == mvm_event_result::error,
          "error reply fails the engine");
    check(engine.state() == mvm_engine_state::failed, "engine failed after error");

    mvm_init_engine timeout_engine(mvm_boot_sequence());

    timeout_engine.start();
    (void) timeout_engine.next();
    timeout_engine.on_timeout();
    check(timeout_engine.state() == mvm_engine_state::failed, "timeout fails the engine");

    mvm_init_engine finishing_engine(mvm_boot_sequence());

    finishing_engine.start();

    for (usz step_index = 0; step_index < mvm_boot_sequence().size(); ++step_index) {
        const mvm_command_desc* desc = finishing_engine.next();
        if (desc == nullptr)
            break;

        (void) finishing_engine.on_notification(desc->cmd, desc->group);
    }

    check(finishing_engine.state() == mvm_engine_state::complete,
          "engine completes the sequence");

    mvm_calibration calibration;

    check(!calibration_complete(calibration), "empty calibration is incomplete");

    calibration.phy_cfg       = 0x330018;
    calibration.calib_flow    = 0x88e10db;
    calibration.calib_event   = 0xb02909b;
    calibration.sections[0]   = {0x2, span<const u8>(phy_data, sizeof phy_data)};
    calibration.section_count = 1;

    check(calibration_complete(calibration), "filled calibration is complete");

    build_phy_config_from_calibration(calibration, command);
    check(equals(command, expected_phy, sizeof expected_phy),
          "calibration feeds the PHY config payload");

    mvm_calibration collected;

    check(calibration_add_nvm(collected, 0xb, span<const u8>(phy_data, 3)),
          "an NVM section is collected");
    check(calibration_add_phy_db(collected, 0x1, span<const u8>(phy_data, 3)),
          "a PHY DB section is collected");
    check(!calibration_complete(collected), "sections alone are not complete");

    collected.phy_cfg = 0x330018;

    check(calibration_complete(collected), "PHY config completes the hand-off");

    for (usz index = 1; index < phy_db_section_max; ++index) {
        check(calibration_add_phy_db(collected, 0x1, span<const u8>(phy_data, 3)),
              "PHY DB sections fill up");
    }

    check(!calibration_add_phy_db(collected, 0x1, span<const u8>(phy_data, 3)),
          "PHY DB capacity is enforced");

    for (usz index = 1; index < nvm_section_max; ++index) {
        check(calibration_add_nvm(collected, 0xb, span<const u8>(phy_data, 3)),
              "NVM sections fill up");
    }

    check(!calibration_add_nvm(collected, 0xb, span<const u8>(phy_data, 3)),
          "NVM capacity is enforced");

    // End-to-end: boot sequence, calibration collection, interface sequence.
    mvm_calibration handoff;
    mvm_init_engine boot_engine(mvm_boot_sequence());

    boot_engine.start();

    while (const mvm_command_desc* desc = boot_engine.next()) {
        (void) boot_engine.on_notification(desc->cmd, desc->group);
    }

    check(boot_engine.state() == mvm_engine_state::complete, "boot sequence replays");

    handoff.phy_cfg     = 0x330018;
    handoff.calib_flow  = 0x88e10db;
    handoff.calib_event = 0xb02909b;

    const u8 e2e_notification[] = {0x02, 0x00, 0x03, 0x00, 0xaa, 0xbb, 0xcc};

    check(calibration_collect_phy_db(
              handoff, span<const u8>(e2e_notification, sizeof e2e_notification)),
          "the boot collects a PHY DB section");
    check(calibration_complete(handoff), "calibration is ready after the boot");

    u8  e2e_stash[512];
    usz e2e_length = 0;

    check(calibration_stash(handoff, e2e_stash, sizeof e2e_stash, e2e_length),
          "the calibration survives the reboot");

    mvm_calibration rebooted;

    check(calibration_restore(span<const u8>(e2e_stash, e2e_length), rebooted),
          "the calibration is restored after the reboot");

    build_phy_config_from_calibration(rebooted, command);
    check(equals(command, expected_phy, sizeof expected_phy),
          "the hand-off drives PHY configuration");

    mvm_init_engine interface_engine(mvm_interface_sequence());

    interface_engine.start();

    for (usz step_index = 0; step_index < mvm_interface_sequence().size(); ++step_index) {
        const mvm_command_desc* desc = interface_engine.next();
        if (desc == nullptr)
            break;

        // Synthetic RX: an unrelated packet, then the matching reply.
        (void) interface_engine.on_notification(0xee, 0x1);
        (void) interface_engine.on_notification(desc->cmd, desc->group);
    }

    check(interface_engine.state() == mvm_engine_state::complete,
          "interface sequence replays");
    check(interface_engine.completed() == mvm_interface_sequence().size(),
          "every interface command completes");

    u8  stash[512];
    usz stash_length = 0;

    check(calibration_stash(handoff, stash, sizeof stash, stash_length),
          "calibration stashes");
    check(stash_length > 16, "stash carries sections");

    const usz good_length = stash_length;

    mvm_calibration restored;

    check(calibration_restore(span<const u8>(stash, good_length), restored),
          "calibration restores");
    check(restored.phy_cfg == handoff.phy_cfg &&
              restored.calib_flow == handoff.calib_flow &&
              restored.calib_event == handoff.calib_event,
          "restored values match");
    check(restored.section_count == handoff.section_count &&
              restored.sections[0].type == handoff.sections[0].type &&
              equals(restored.sections[0].data.data(), handoff.sections[0].data.data(),
                     handoff.sections[0].data.size()),
          "restored PHY DB section matches");

    stash[0] ^= 1;

    check(!calibration_restore(span<const u8>(stash, good_length), restored),
          "corrupt stash is rejected");

    stash[0] ^= 1;

    check(!calibration_restore(span<const u8>(stash, good_length - 1), restored),
          "truncated stash is rejected");

    check(!calibration_stash(handoff, stash, 8, stash_length), "stash respects capacity");

    const u8 phy_notification[] = {0x03, 0x00, 0x02, 0x00, 0xaa, 0xbb};

    phy_db_notification parsed_notification;

    check(parse_phy_db_notification(
              span<const u8>(phy_notification, sizeof phy_notification),
              parsed_notification),
          "PHY DB notification parses");
    check(parsed_notification.type == 0x3 && parsed_notification.data.size() == 2 &&
              parsed_notification.data[1] == 0xbb,
          "PHY DB notification fields");
    check(!parse_phy_db_notification(span<const u8>(phy_notification, 5),
                                     parsed_notification),
          "short PHY DB notification is rejected");

    mvm_calibration notification_calibration;

    check(calibration_collect_phy_db(
              notification_calibration,
              span<const u8>(phy_notification, sizeof phy_notification)),
          "PHY DB notification is collected");
    check(notification_calibration.section_count == 1 &&
              notification_calibration.sections[0].type == 0x3,
          "collected PHY DB section");

    const u8 nvm_reply[] = {0x10, 0x00, 0x02, 0x00, 0xe4, 0x01, 0x00, 0x00, 0xaa, 0xbb};

    nvm_access_response parsed_nvm;

    check(parse_nvm_access_response(span<const u8>(nvm_reply, sizeof nvm_reply),
                                    parsed_nvm),
          "NVM reply parses");
    check(parsed_nvm.offset == 0x10 && parsed_nvm.returned == 2 &&
              parsed_nvm.section_size == 0x1e4 && parsed_nvm.status == 0,
          "NVM reply fields");
    check(parsed_nvm.data.size() == 2 && parsed_nvm.data[0] == 0xaa, "NVM reply data");
    check(!parse_nvm_access_response(span<const u8>(nvm_reply, 7), parsed_nvm),
          "short NVM reply is rejected");

    const u8 bad_nvm_reply[] = {0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0xaa};

    check(!parse_nvm_access_response(span<const u8>(bad_nvm_reply, sizeof bad_nvm_reply),
                                     parsed_nvm),
          "NVM reply longer than its payload is rejected");

    mac_ctx_sta context;

    context.id_and_color = 0x00010203;
    context.action       = 1;
    context.mac_type     = 2;
    context.tsf_id       = 3;

    for (usz index = 0; index < 6; ++index) {
        context.node_addr[index]  = static_cast<u8>(0x10 + index);
        context.bssid_addr[index] = static_cast<u8>(0x20 + index);
    }

    context.ac[0].cw_min     = 0x0010;
    context.ac[0].cw_max     = 0x03ff;
    context.ac[0].aifsn      = 3;
    context.ac[0].fifos_mask = 0;
    context.ac[0].edca_txop  = 0x0020;
    context.bi               = 0x64;

    build_mac_ctx_sta_cmd(context, command);

    check(command[0] == 0x03 && command[1] == 0x02 && command[2] == 0x01 &&
              command[3] == 0x00,
          "MAC context id is little endian");
    check(command[4] == 1 && command[8] == 2 && command[12] == 3,
          "MAC context action and type");
    check(command[16] == 0x10 && command[21] == 0x15, "MAC context node address");
    check(command[24] == 0x20 && command[29] == 0x25, "MAC context bssid address");
    check(command[60] == 0x10 && command[61] == 0x00, "AC cw_min");
    check(command[62] == 0xff && command[63] == 0x03, "AC cw_max");
    check(command[64] == 3, "AC aifsn");
    check(command[66] == 0x20 && command[67] == 0x00, "AC txop");
    check(command[100] == 0, "STA is_assoc");
    check(command[116] == 0x64, "STA beacon interval");
    check(command[mac_ctx_cmd_bytes - 1] == 0, "STA union is padded");

    add_sta_cmd station;

    station.add_modify     = 1;
    station.mac_id_n_color = 0x04030201;
    station.sta_id         = 5;
    station.assoc_id       = 0x1234;
    station.tfd_queue_msk  = 0x80000001;

    build_add_sta_cmd(station, command);

    check(command[0] == 1, "ADD_STA add_modify");
    check(command[4] == 0x01 && command[5] == 0x02 && command[7] == 0x04,
          "ADD_STA mac id is little endian");
    check(command[16] == 5, "ADD_STA sta id");
    check(command[36] == 0x34 && command[37] == 0x12, "ADD_STA assoc id");
    check(command[40] == 0x01 && command[43] == 0x80, "ADD_STA tfd queue mask");

    const span<const u8> sf_cfg = default_sf_cfg();

    check(sf_cfg.size() == sf_cfg_cmd_bytes, "SF config has the captured size");
    check(sf_cfg[0] == 0x03 && sf_cfg[4] == 0x00 && sf_cfg[5] == 0x10,
          "SF config header");
    check(sf_cfg[12] == 0x40 && sf_cfg[15] == 0x00, "SF config watermark");

    u8  step_payload[160];
    usz step_length = 0;

    for (usz index = 0; index < mvm_interface_sequence().size(); ++index) {
        const mvm_command_desc step = mvm_interface_sequence()[index];

        if (step.cmd == hcmd_phy_db || step.cmd == hcmd_mac_context ||
            step.cmd == hcmd_paging_block)
            continue;

        check(mvm_step_payload(step, step_payload, sizeof step_payload, step_length),
              step.name);
    }

    check(mvm_step_payload(mvm_interface_sequence()[0], step_payload, sizeof step_payload,
                           step_length) &&
              step_length == 4 && step_payload[0] == 3,
          "TX_ANT step payload");

    check(mvm_step_payload(mvm_interface_sequence()[3], step_payload, sizeof step_payload,
                           step_length) &&
              step_length == 0,
          "shared memory step has no payload");

    check(mvm_step_payload(mvm_interface_sequence()[25], step_payload,
                           sizeof step_payload, step_length) &&
              step_length == 4 && step_payload[0] == 0,
          "DQA step payload");

    check(!mvm_step_payload(mvm_interface_sequence()[6], step_payload,
                            sizeof step_payload, step_length),
          "PHY DB step needs dynamic data");

    mvm_init_engine skip_engine(mvm_boot_sequence());

    skip_engine.start();
    (void) skip_engine.next();
    skip_engine.skip();
    check(skip_engine.index() == 1 && skip_engine.completed() == 0,
          "skip advances without completing");

    add_sta_cmd_v10 station_v10;

    station_v10.add_modify     = 1;
    station_v10.mac_id_n_color = 0x04030201;
    station_v10.sta_id         = 5;
    station_v10.assoc_id       = 0x1234;
    station_v10.tfd_queue_msk  = 0x80000001;
    station_v10.rx_ba_window   = 0x40;
    station_v10.sp_length      = 3;
    station_v10.uapsd_acs      = 0x5;

    build_add_sta_cmd_v10(station_v10, command);

    check(command[0] == 1, "ADD_STA v10 add_modify");
    check(command[4] == 0x01 && command[7] == 0x04, "ADD_STA v10 mac id");
    check(command[16] == 5, "ADD_STA v10 sta id");
    check(command[36] == 0x34 && command[37] == 0x12, "ADD_STA v10 assoc id");
    check(command[40] == 0x01 && command[43] == 0x80, "ADD_STA v10 tfd queue mask");
    check(command[44] == 0x40 && command[46] == 3 && command[47] == 5,
          "ADD_STA v10 tail fields");

    calibration_collector collector;

    u8 nvm_payload[] = {0x00, 0x00, 0x03, 0x00, 0xe4, 0x01, 0x00, 0x00, 0x11, 0x22, 0x33};

    check(collector.on_nvm_response(10, span<const u8>(nvm_payload, sizeof nvm_payload)),
          "NVM reply is collected");

    nvm_payload[8] = 0x99;

    check(collector.calibration().nvm_count == 1 &&
              collector.calibration().nvm[0].type == 10 &&
              collector.calibration().nvm[0].data[0] == 0x11,
          "NVM section is copied into the collector");

    const u8 collect_phy[] = {0x03, 0x00, 0x02, 0x00, 0xaa, 0xbb};

    check(collector.on_notification(hcmd_calib_phy_db, 0,
                                    span<const u8>(collect_phy, sizeof collect_phy)),
          "PHY DB notification is collected");
    check(collector.calibration().section_count == 1 &&
              collector.calibration().sections[0].data[1] == 0xbb,
          "PHY DB section is copied");
    check(!collector.on_notification(0x99, 0, span<const u8>()),
          "unrelated notification is ignored");

    u8  collector_stash[512];
    usz collector_length = 0;

    check(collector.stash(collector_stash, sizeof collector_stash, collector_length),
          "collector stashes");

    mvm_calibration collector_restored;

    check(calibration_restore(span<const u8>(collector_stash, collector_length),
                              collector_restored),
          "collector stash restores");
    check(collector_restored.nvm_count == 1 && collector_restored.section_count == 1,
          "collector stash contents");

    const u8 nvm_empty[] = {0x00, 0x00, 0x00, 0x00, 0xe4, 0x01, 0x00, 0x00};

    for (usz index = 1; index < nvm_section_max; ++index) {
        check(collector.on_nvm_response(10, span<const u8>(nvm_empty, sizeof nvm_empty)),
              "NVM section fills");
    }

    check(!collector.on_nvm_response(10, span<const u8>(nvm_empty, sizeof nvm_empty)),
          "NVM section capacity is enforced");

    calibration_collector error_collector;

    const u8 nvm_error[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x00};

    check(
        error_collector.on_nvm_response(10, span<const u8>(nvm_error, sizeof nvm_error)),
        "an error NVM reply is consumed");
    check(error_collector.calibration().nvm_count == 0,
          "an error NVM reply stores nothing");

    mvm_calibration paged;

    paged.phy_cfg = 0x330018;

    (void) calibration_add_phy_db(paged, 0x1, span<const u8>(phy_data, sizeof phy_data));
    (void) calibration_add_phy_db(paged, 0x2, span<const u8>(phy_data, sizeof phy_data));

    usz paged_index  = 0;
    usz paged_filled = 0;

    for (usz index = 0; index < mvm_interface_sequence().size(); ++index) {
        const mvm_command_desc step = mvm_interface_sequence()[index];

        if (step.cmd != hcmd_phy_db)
            continue;

        u8  payload[160];
        usz payload_length = 0;

        const bool available = paged_index < paged.section_count;
        const bool filled    = mvm_step_payload(step, payload, sizeof payload,
                                                payload_length, &paged, &paged_index);

        check(filled == available, "PHY DB steps consume the stash in order");

        if (!filled)
            continue;

        ++paged_filled;
        check(payload_length == 4 + sizeof phy_data, "PHY DB payload length");
        check(payload[0] == static_cast<u8>(paged_filled), "PHY DB section type");
    }

    check(paged_filled == paged.section_count && paged_index == paged.section_count,
          "the whole stash is replayed once");

    mvm_calibration many;

    many.phy_cfg = 0x1;

    for (usz index = 0; index < nvm_section_max; ++index) {
        (void) calibration_add_nvm(many, static_cast<astia::u16>(index),
                                   span<const u8>(phy_data, sizeof phy_data));
    }

    for (usz index = 0; index < phy_db_section_max; ++index) {
        (void) calibration_add_phy_db(many, static_cast<astia::u16>(index),
                                      span<const u8>(phy_data, sizeof phy_data));
    }

    u8  many_stash[1024];
    usz many_length = 0;

    check(calibration_stash(many, many_stash, sizeof many_stash, many_length),
          "a full calibration stashes");

    mvm_calibration many_restored;

    check(calibration_restore(span<const u8>(many_stash, many_length), many_restored),
          "a full calibration restores");
    check(many_restored.nvm_count == nvm_section_max &&
              many_restored.section_count == phy_db_section_max,
          "full calibration counts");
    check(many_restored.nvm[7].type == 7 && many_restored.sections[5].type == 5,
          "full calibration section order");

    mvm_init_engine idle_engine(mvm_boot_sequence());

    idle_engine.start();
    idle_engine.skip();
    check(idle_engine.index() == 0, "skip without an outstanding command is a no-op");

    u8 smem_payload[shared_mem_cfg_bytes]{};

    for (usz index = 0; index < shared_mem_cfg_bytes; ++index) {
        smem_payload[index] = static_cast<u8>(index);
    }

    shared_mem_cfg smem;

    check(parse_shared_mem_cfg(span<const u8>(smem_payload, sizeof smem_payload), smem),
          "the shared memory reply parses");
    check(smem.shared_mem_addr == 0x03020100 && smem.shared_mem_size == 0x07060504,
          "shared memory address fields");
    check(smem.txfifo_size[0] == 0x17161514 && smem.rxfifo_size[0] == 0x37363534,
          "fifo size fields");
    check(smem.page_buff_addr == 0x3f3e3d3c && smem.internal_txfifo_addr == 0x4b4a4948,
          "page buffer and internal fifo fields");
    check(!parse_shared_mem_cfg(span<const u8>(smem_payload, 96), smem),
          "a short shared memory reply is rejected");

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("mvm commands: all checks passed\n");

    return 0;
}
