#include "driver.hpp"

#include <astia/arch/timer.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/heap.hpp>
#include <astia/module.hpp>

#include "dma.hpp"
#include "firmware.hpp"
#include "firmware_loader.hpp"
#include "mvm.hpp"
#include "registers.hpp"
#include "rx.hpp"

namespace {
    using logs = astia::log::context<"intel8265">;
} // namespace

namespace astia::intel8265 {
    namespace {
        constexpr astia::u16 intel_vendor  = 0x8086;
        constexpr astia::u16 wireless_8265 = 0x24fd;

        astia::u16 le16(const astia::u8* data) {
            return static_cast<astia::u16>(data[0]) | static_cast<astia::u16>(data[1])
                                                          << 8;
        }

        constexpr char firmware_path[]    = "/firmware/iwlwifi-8265-36.ucode";
        constexpr char calibration_path[] = "/firmware/calibration.bin";
        // DMA region slot for the paging blocks (RX uses 0-2, TX 3-5).
        constexpr astia::usz paging_region      = 6;
        constexpr astia::usz firmware_max_bytes = 4 * 1024 * 1024;

        driver instance;
    } // namespace

    void pcie_platform::attach(astia::hw::pci_mmio_region& bar) {
        _base = reinterpret_cast<volatile astia::u8*>(bar.base());
    }

    astia::u32 pcie_platform::read32(astia::u32 offset) {
        return *reinterpret_cast<volatile astia::u32*>(_base + offset);
    }

    void pcie_platform::write32(astia::u32 offset, astia::u32 value) {
        *reinterpret_cast<volatile astia::u32*>(_base + offset) = value;
    }

    void pcie_platform::udelay(astia::u32 microseconds) {
        if (astia::arch::timer_resolution_ns() == 0)
            return;

        const astia::u64 start = astia::arch::timer_ns();
        const astia::u64 span  = static_cast<astia::u64>(microseconds) * 1000;
        const astia::u64 spins = static_cast<astia::u64>(microseconds) * 2 + 16;

        for (astia::u64 spin = 0; spin < spins; ++spin) {
            if (astia::arch::timer_ns() - start >= span)
                return;
        }
    }

    const char* driver::name() const {
        return "intel8265";
    }

    bool driver::match(const astia::hw::device_info& info) const {
        const auto* pci = astia::hw::pci_device_info::get(info);

        return pci != nullptr && pci->device().vendor_id == intel_vendor &&
               pci->device().device_id == wireless_8265;
    }

    astia::core::task<astia::i64> driver::probe(const astia::hw::device_info& info) {
        const auto* pci = astia::hw::pci_device_info::get(info);

        if (pci == nullptr || _pci != nullptr)
            co_return -ENODEV;

        astia::hw::pci_device* stable = astia::hw::pci_devices().find(pci->device().bdf);
        if (stable == nullptr)
            co_return -ENODEV;

        if (!astia::hw::pci_enable_memory(*stable) ||
            !astia::hw::pci_enable_bus_master(stable))
            co_return -EIO;

        _bus_master = true;
        _pci        = stable;

        if (!_bar.acquire(*stable, 0)) {
            detach();

            co_return -EIO;
        }

        _platform.attach(_bar);

        const astia::hw::pci_bar& bar = stable->bars[0];

        logs::info("bar0 present=%d io=%d addr=%llx size=%llx mapped=%llx "
                   "region_base=%llx region_len=%llx",
                   bar.present ? 1 : 0, bar.io ? 1 : 0,
                   static_cast<unsigned long long>(bar.address),
                   static_cast<unsigned long long>(bar.size),
                   static_cast<unsigned long long>(bar.mapped),
                   static_cast<unsigned long long>(_bar.base()),
                   static_cast<unsigned long long>(_bar.length()));
        logs::info("bar0 pci_command=%x bus_master=%d hw_if_enable=%d",
                   static_cast<unsigned>(stable->command),
                   stable->bus_master_enabled ? 1 : 0,
                   (stable->command & 2u) != 0 ? 1 : 0);
        logs::info("bar0 mapped hw_rev=%x hw_if=%x gp_cntrl=%x gio=%x",
                   static_cast<unsigned>(_link.read(csr_hw_rev)),
                   static_cast<unsigned>(_link.read(csr_hw_if_config)),
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_gio)));
        astia::log::flush();

        log_device_state("probe");
        log_power_state("probe");

        const bool prepared = _link.prepare_card_hw();

        logs::info("prepare_card_hw=%d hw_if=%x gp_cntrl=%x", prepared ? 1 : 0,
                   static_cast<unsigned>(_link.read(csr_hw_if_config)),
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)));
        astia::log::flush();

        const bool apm = prepared && _link.apm_init();

        logs::info("apm_init=%d", apm ? 1 : 0);
        astia::log::flush();

        if (!apm) {
            logs::error("bring-up failed");
            detach();

            co_return -EIO;
        }

        if (!_rx.init()) {
            logs::error("rx queue init failed");
            detach();

            co_return -EIO;
        }

        logs::info("rx queue ready");
        astia::log::flush();

        if (!_tx.init()) {
            logs::error("command queue init failed");
            detach();

            co_return -EIO;
        }

        logs::info("command queue ready");
        astia::log::flush();

        if (!_nvm_data.allocate(16, true) || !_rx_scratch.allocate(16, true)) {
            logs::error("rx scratch allocation failed");
            detach();

            co_return -ENOMEM;
        }

        if (!_keep_warm.allocate(1, true)) {
            logs::error("keep-warm allocation failed");
            detach();

            co_return -ENOMEM;
        }

        _link.write(fh_kw_mem_addr, static_cast<astia::u32>(_keep_warm.physical() >> 4));

        if (_link.grab_nic_access()) {
            // Set bits only: the hardware already enables FIFO bits here.
            _link.write_prph(scd_gp_ctrl, _link.read_prph(scd_gp_ctrl) |
                                              scd_gp_ctrl_auto_active |
                                              scd_gp_ctrl_enable_31q);
            _link.release_nic_access();
        }

        logs::info("keep-warm ready");
        astia::log::flush();

        logs::info("8265 ready hw_rev=%x", static_cast<unsigned>(_link.read(csr_hw_rev)));

        astia::mm::dma_buffer raw;

        if (!raw.allocate((firmware_max_bytes + astia::mm::heap::page_bytes - 1) /
                              astia::mm::heap::page_bytes,
                          true)) {
            logs::error("firmware buffer allocation failed");
            detach();

            co_return -ENOMEM;
        }

        const auto read_result = co_await astia::module::read_registered(
            firmware_path, raw.data(), static_cast<astia::u32>(firmware_max_bytes), 0);

        const astia::i64 loaded = read_result ? read_result.value : 0;

        if (loaded <= 0) {
            logs::error("firmware read failed rc=%d", static_cast<int>(loaded));
            detach();

            co_return -ENOENT;
        }

        firmware             parsed;
        const firmware_error parse_error = parse_firmware(
            astia::span<const astia::u8>(static_cast<astia::u8*>(raw.data()),
                                         static_cast<astia::usz>(loaded)),
            parsed);

        if (parse_error != firmware_error::none) {
            logs::error("firmware parse failed: %s", firmware_error_name(parse_error));
            detach();

            co_return -EINVAL;
        }

        mvm_calibration calibration;

        {
            astia::mm::dma_buffer stored;

            if (stored.allocate(4, true)) {
                const auto stash_result = co_await astia::module::read_registered(
                    calibration_path, stored.data(),
                    static_cast<astia::u32>(stored.pages() * astia::mm::heap::page_bytes),
                    0);
                const astia::i64 stash_bytes = stash_result ? stash_result.value : 0;

                if (stash_bytes > 0 &&
                    calibration_restore(astia::span<const astia::u8>(
                                            static_cast<astia::u8*>(stored.data()),
                                            static_cast<astia::usz>(stash_bytes)),
                                        calibration))
                    logs::info("calibration nvm=%u phy_db=%u",
                               static_cast<unsigned>(calibration.nvm_count),
                               static_cast<unsigned>(calibration.section_count));
            }
        }

        _link.enable_fw_load();

        logs::info("fw load armed gp_cntrl=%x gp1=%x",
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp1)));
        astia::log::flush();

        kernel_dma_allocator dma;
        firmware_loader      loader(_link, dma);

        // The runtime image runs standalone: iwlwifi boots the init image
        // first, but restarting the device afterwards never brings the CPU
        // back, and the runtime image comes alive on a cold boot.
        if (!loader.load(parsed.runtime)) {
            logs::error("runtime firmware upload failed");
            detach();

            co_return -EIO;
        }

        logs::info("runtime firmware uploaded sections=%u",
                   static_cast<unsigned>(parsed.runtime.count));
        astia::log::flush();

        _link.write(csr_int, 0xffffffff);

        if (!_link.wait_alive()) {
            logs::error("runtime firmware did not signal ALIVE");
            detach();

            co_return -EIO;
        }

        alive_data runtime_alive;

        const bool runtime_ok =
            collect_alive(runtime_alive) && runtime_alive.status == alive_status_ok;

        logs::info("runtime alive status=%x lmac=%u.%u error_tbl=%x scd=%x",
                   static_cast<unsigned>(runtime_alive.status),
                   static_cast<unsigned>(runtime_alive.lmac_major),
                   static_cast<unsigned>(runtime_alive.lmac_minor),
                   static_cast<unsigned>(runtime_alive.error_event_table),
                   static_cast<unsigned>(runtime_alive.scd_base));
        astia::log::flush();

        // iwl_trans_fw_alive runs after the ALIVE notification is consumed,
        // not from the interrupt bit: the uCode is still initializing its own
        // scheduler before that, and programming the queue early leaves it
        // unable to fetch past the first TFD.
        if (!_tx.start(runtime_alive.scd_base)) {
            logs::error("command queue start failed");
            detach();

            co_return -EIO;
        }

        log_device_state("runtime alive");
        log_scd_state("runtime alive");

        if (parsed.paging_size != 0)
            (void) send_paging(parsed.runtime, parsed.paging_size);

        (void) send_mvm_command(hcmd_shared_mem, group_shared_mem, span<const u8>());

        {
            u8 mvm_command[32];

            build_tx_ant_cmd(3, mvm_command);
            (void) send_mvm_command(hcmd_tx_ant, 0x1,
                                    span<const u8>(mvm_command, tx_ant_cmd_bytes));

            if (calibration.phy_cfg != 0)
                build_phy_config_from_calibration(calibration, mvm_command);
            else
                build_phy_cfg_cmd(0x330018, 0x88e10db, 0xb02909b, mvm_command);

            (void) send_mvm_command(hcmd_phy_cfg, 0x1,
                                    span<const u8>(mvm_command, phy_cfg_cmd_bytes));

            for (usz index = 0; index < calibration.section_count; ++index) {
                u8  phy_db[160];
                usz phy_db_length = 0;

                if (build_phy_db_cmd(calibration.sections[index].type,
                                     calibration.sections[index].data, phy_db,
                                     sizeof phy_db, phy_db_length))
                    (void) send_mvm_command(hcmd_phy_db, 0x1,
                                            span<const u8>(phy_db, phy_db_length));
            }

            // iwlwifi asks for the world regulatory domain ("ZZ", source 16).
            build_mcc_update_cmd(0x5a5a, 0x10, 0, mvm_command);
            (void) send_mvm_command(hcmd_mcc_update, 0x1,
                                    span<const u8>(mvm_command, mcc_update_cmd_bytes));
        }

        log_scd_state("after mvm");

        // The engine can drive the captured interface sequence once the
        // hardware path is unblocked; it is dormant until then.
        constexpr bool replay_with_engine = false;
        if (replay_with_engine) {
            mvm_init_engine engine(mvm_interface_sequence());

            u8  mvm_command[160];
            usz phy_db_index = 0;

            engine.start();

            while (const mvm_command_desc* step = engine.next()) {
                usz length = 0;

                if (!mvm_step_payload(*step, mvm_command, sizeof mvm_command, length,
                                      &calibration, &phy_db_index)) {
                    logs::info("mvm step %s needs dynamic payload", step->name);
                    engine.skip();

                    continue;
                }

                if (!send_mvm_command(step->cmd, step->group,
                                      span<const u8>(mvm_command, length))) {
                    engine.on_timeout();

                    break;
                }

                (void) engine.on_notification(step->cmd, step->group);
            }

            logs::info("mvm engine state=%u completed=%u",
                       static_cast<unsigned>(engine.state()),
                       static_cast<unsigned>(engine.completed()));
            astia::log::flush();
        }

        if (_link.grab_nic_access()) {
            const astia::u32 mac0 = _link.read_prph(prph_wfmp_mac_addr_0);
            const astia::u32 mac1 = _link.read_prph(prph_wfmp_mac_addr_1);

            _link.release_nic_access();

            const astia::u8* a = reinterpret_cast<const astia::u8*>(&mac0);
            const astia::u8* b = reinterpret_cast<const astia::u8*>(&mac1);

            logs::info("mac %x:%x:%x:%x:%x:%x", static_cast<unsigned>(a[3]),
                       static_cast<unsigned>(a[2]), static_cast<unsigned>(a[1]),
                       static_cast<unsigned>(a[0]), static_cast<unsigned>(b[1]),
                       static_cast<unsigned>(b[0]));
            astia::log::flush();
        }

        if (runtime_alive.error_event_table != 0 && _link.grab_nic_access()) {
            astia::u32 words[16]{};

            if (_link.read_mem(runtime_alive.error_event_table, words, 16)) {
                for (astia::usz index = 0; index < 16; ++index) {
                    logs::info("err[%u]=%x", static_cast<unsigned>(index),
                               static_cast<unsigned>(words[index]));
                }
            }

            _link.release_nic_access();
            astia::log::flush();
        }

        // Clear interrupt latches left from the INIT ALIVE before probing
        // the command path, so the status after a send is meaningful.
        _link.write(csr_fh_int_status, _link.read(csr_fh_int_status));
        _link.write(csr_int, 0xffffffff);

        _rx.reset_events();

        const astia::u16 sections[] = {10};
        const astia::u8  mac[]      = {0xf8, 0x34, 0x41, 0x26, 0x4a, 0x58};

        for (astia::u16 section : sections) {
            const span<u8> section_data(static_cast<u8*>(_nvm_data.data()),
                                        _nvm_data.pages() * astia::mm::heap::page_bytes);
            astia::u32     total = 0;

            if (!read_nvm_section(section, section_data, total)) {
                logs::info("nvm %u read failed", static_cast<unsigned>(section));
                astia::log::flush();

                continue;
            }

            logs::info(
                "nvm %u total=%u head=%x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x",
                static_cast<unsigned>(section), static_cast<unsigned>(total),
                static_cast<unsigned>(section_data[0]),
                static_cast<unsigned>(section_data[1]),
                static_cast<unsigned>(section_data[2]),
                static_cast<unsigned>(section_data[3]),
                static_cast<unsigned>(section_data[4]),
                static_cast<unsigned>(section_data[5]),
                static_cast<unsigned>(section_data[6]),
                static_cast<unsigned>(section_data[7]),
                static_cast<unsigned>(section_data[8]),
                static_cast<unsigned>(section_data[9]),
                static_cast<unsigned>(section_data[10]),
                static_cast<unsigned>(section_data[11]),
                static_cast<unsigned>(section_data[12]),
                static_cast<unsigned>(section_data[13]),
                static_cast<unsigned>(section_data[14]),
                static_cast<unsigned>(section_data[15]));

            bool found = false;

            for (astia::usz index = 0; index + sizeof mac <= total && !found; ++index) {
                bool equal = true;

                for (astia::usz byte = 0; byte < sizeof mac; ++byte) {
                    if (section_data[index + byte] != mac[byte])
                        equal = false;
                }

                found = equal;
            }

            logs::info("nvm %u mac found=%d", static_cast<unsigned>(section),
                       found ? 1 : 0);
            astia::log::flush();
        }

        for (astia::usz index = 0; index < 6; ++index) {
            logs::info("buf%u=%x", static_cast<unsigned>(index),
                       static_cast<unsigned>(_rx.buffer_word(index)));
        }

        astia::log::flush();

        for (astia::usz index = 0; index < _rx.event_count(); ++index) {
            const rx_event& event = _rx.events()[index];

            logs::info(
                "rxev kind=%u read=%u closed=%u len=%u need=%u",
                static_cast<unsigned>(event.kind), static_cast<unsigned>(event.read),
                static_cast<unsigned>(event.closed), static_cast<unsigned>(event.length),
                static_cast<unsigned>(event.needed));
        }

        astia::log::flush();

        {
            const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                   _rx_scratch.pages() * astia::mm::heap::page_bytes);
            rx_packet      extra;

            while (_rx.next_frame(scratch, extra)) {
                logs::info("pkt cmd=%x group=%x len=%u", static_cast<unsigned>(extra.cmd),
                           static_cast<unsigned>(extra.group),
                           static_cast<unsigned>(extra.length));

                for (astia::usz index = 0; index < extra.payload_length && index < 12;
                     ++index) {
                    logs::info("  d[%u]=%x", static_cast<unsigned>(index),
                               static_cast<unsigned>(extra.payload[index]));
                }
            }

            astia::log::flush();
        }

        if (false) {
            logs::info("scd_base before=%x after=%x",
                       static_cast<unsigned>(_tx.scd_base_before()),
                       static_cast<unsigned>(_tx.scd_base()));

            if (_link.grab_nic_access()) {
                astia::u32 context[2]{};

                (void) _link.read_mem(_tx.scd_base() + scd_context_queue_offset(0),
                                      context, 2);
                logs::info("scd rdptr=%x wrptr=%x",
                           static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                           static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))));
                logs::info("scd en=%x active=%x ctx=%x %x cbbc=%x",
                           static_cast<unsigned>(_link.read_prph(scd_en_ctrl)),
                           static_cast<unsigned>(_link.read_prph(scd_active)),
                           static_cast<unsigned>(context[0]),
                           static_cast<unsigned>(context[1]),
                           static_cast<unsigned>(_link.read(fh_mem_cbbc_queue(0))));
                _link.release_nic_access();
            }

            logs::info("nvm sw read failed wrptr=%x fh=%x int=%x tssr=%x fh_err=%x",
                       static_cast<unsigned>(_link.read(hbus_targ_wrptr)),
                       static_cast<unsigned>(_link.read(csr_fh_int_status)),
                       static_cast<unsigned>(_link.read(csr_int)),
                       static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                       static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)));

            if (_link.grab_nic_access()) {
                logs::info("scd queue status=%x", static_cast<unsigned>(_link.read_prph(
                                                      scd_queue_status_bits(0))));
                _link.release_nic_access();
            }
        }

        astia::log::flush();

        const astia::u8 echo_payload[] = {0x41, 0x42, 0x43};

        if (_tx.send(0x3, 0, span<const u8>(echo_payload, sizeof echo_payload))) {
            const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                                   _rx_scratch.pages() * astia::mm::heap::page_bytes);
            rx_packet      response;

            bool replied = false;

            for (astia::u32 attempt = 0; attempt < 2000 && !replied; ++attempt) {
                if (!_rx.next_frame(scratch, response)) {
                    _link.delay(100);

                    continue;
                }

                logs::info("echo rx cmd=%x group=%x len=%u",
                           static_cast<unsigned>(response.cmd),
                           static_cast<unsigned>(response.group),
                           static_cast<unsigned>(response.length));

                if (response.cmd == 0x3) {
                    replied = true;

                    logs::info("echo reply len=%u first=%x",
                               static_cast<unsigned>(response.length),
                               static_cast<unsigned>(response.payload[0]));
                }
            }

            logs::info("echo replied=%d", replied ? 1 : 0);

            if (_link.grab_nic_access()) {
                logs::info(
                    "echo scd sts=%x rd=%x wr=%x",
                    static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
                    static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                    static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))));
                _link.release_nic_access();
            }

            astia::log::flush();
        }

        if (!runtime_ok) {
            logs::error("runtime ALIVE notification invalid");
            detach();

            co_return -EIO;
        }

        if (!astia::wifi::register_device(_radio)) {
            detach();

            co_return -ENODEV;
        }

        logs::info("radio published");
        astia::log::flush();

        _published = &_radio;

        co_return 0;
    }

    astia::core::task<astia::i64> driver::start(const astia::hw::device_info&) {
        co_return 0;
    }

    astia::core::task<void> driver::stop(const astia::hw::device_info&) {
        co_return astia::error_t::enone;
    }

    astia::core::task<void> driver::remove(const astia::hw::device_info&) {
        detach();

        co_return astia::error_t::enone;
    }

    bool driver::collect_alive(alive_data& out) {
        rx_packet      packet;
        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);

        for (u32 attempt = 0; attempt < 2000; ++attempt) {
            if (!_rx.next_frame(scratch, packet)) {
                _link.delay(100);

                continue;
            }

            const bool is_alive = packet.cmd == 1 && packet.group == 0;
            const bool parsed =
                is_alive &&
                parse_alive(span<const u8>(packet.payload, packet.payload_length), out);

            logs::info("rx cmd=%x group=%x len=%u", static_cast<unsigned>(packet.cmd),
                       static_cast<unsigned>(packet.group),
                       static_cast<unsigned>(packet.length));
            astia::log::flush();

            if (parsed)
                return true;
        }

        return false;
    }

    void driver::log_device_state(const char* tag) {
        logs::info("%s gp=%x hw_if=%x tssr=%x txerr=%x", tag,
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_hw_if_config)),
                   static_cast<unsigned>(_link.read(fh_tssr_tx_status_reg)),
                   static_cast<unsigned>(_link.read(fh_tssr_tx_error_reg)));

        if (_link.grab_nic_access()) {
            logs::info(
                "%s cpu1=%x cpu2=%x arc1=%x lmac1=%x lmac2=%x hpm=%x release=%x gp2=%x",
                tag, static_cast<unsigned>(_link.read_prph(prph_sb_cpu1_status)),
                static_cast<unsigned>(_link.read_prph(prph_sb_cpu2_status)),
                static_cast<unsigned>(_link.read_prph(prph_arc1_pd_status)),
                static_cast<unsigned>(_link.read_prph(prph_lmac1_pd_status)),
                static_cast<unsigned>(_link.read_prph(prph_lmac2_pd_status)),
                static_cast<unsigned>(_link.read_prph(prph_secondary_state)),
                static_cast<unsigned>(_link.read_prph(prph_release_cpu_reset)),
                static_cast<unsigned>(_link.read_prph(prph_wfpm_gp2)));
            logs::info("%s apmg ctrl=%x en=%x dis=%x stt=%x", tag,
                       static_cast<unsigned>(_link.read_prph(prph_apmg_clk_ctrl)),
                       static_cast<unsigned>(_link.read_prph(prph_apmg_clk_en)),
                       static_cast<unsigned>(_link.read_prph(prph_apmg_clk_dis)),
                       static_cast<unsigned>(_link.read_prph(prph_apmg_pcidev_stt)));
            _link.release_nic_access();
        }

        astia::log::flush();
    }

    void driver::log_power_state(const char* tag) {
        u8 pcie_offset = 0;
        u8 pm_offset   = 0;

        for (usz index = 0; index < _pci->capability_count; ++index) {
            const astia::hw::pci_capability& capability = _pci->capabilities[index];

            if (capability.id == 0x10)
                pcie_offset = capability.offset;
            else if (capability.id == 0x01)
                pm_offset = capability.offset;
        }

        u16 device_control  = 0;
        u16 device_control2 = 0;
        u16 link_control    = 0;
        u16 link_status     = 0;
        u16 pmcsr           = 0;

        if (pcie_offset != 0) {
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x08,
                                                device_control);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x10,
                                                link_control);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x12,
                                                link_status);
            (void) astia::hw::pci_config_read16(_pci->bdf, pcie_offset + 0x28,
                                                device_control2);
        }

        if (pm_offset != 0)
            (void) astia::hw::pci_config_read16(_pci->bdf, pm_offset + 0x04, pmcsr);

        logs::info("%s pci link_ctl=%x link_sts=%x dev_ctl=%x dev_ctl2=%x pmcsr=%x", tag,
                   static_cast<unsigned>(link_control),
                   static_cast<unsigned>(link_status),
                   static_cast<unsigned>(device_control),
                   static_cast<unsigned>(device_control2), static_cast<unsigned>(pmcsr));
        astia::log::flush();
    }

    void driver::log_scd_state(const char* tag) {
        if (!_link.grab_nic_access())
            return;

        u32 context[2]{};

        (void) _link.read_mem(_tx.scd_base() + scd_context_queue_offset(0), context, 2);

        logs::info(
            "%s scd en=%x active=%x txfact=%x sts=%x rd=%x wr=%x ctx=%x %x cbbc=%x "
            "dram=%x",
            tag, static_cast<unsigned>(_link.read_prph(scd_en_ctrl)),
            static_cast<unsigned>(_link.read_prph(scd_active)),
            static_cast<unsigned>(_link.read_prph(scd_txfact)),
            static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
            static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
            static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))),
            static_cast<unsigned>(context[0]), static_cast<unsigned>(context[1]),
            static_cast<unsigned>(_link.read(fh_mem_cbbc_queue(0))),
            static_cast<unsigned>(_link.read_prph(scd_dram_base_addr)));
        _link.release_nic_access();
        astia::log::flush();
    }

    bool driver::send_paging(const firmware_image& image, u32 paging_size) {
        // iwl_init_paging: the sections after the paging separator are the
        // CSS page and the paging image.  The runtime image is paged, so the
        // uCode needs the paging blocks in DRAM before it can run paged code.
        usz separator = 0;

        while (separator < image.count &&
               image.sections[separator].offset != paging_separator) {
            ++separator;
        }

        if (separator + 2 >= image.count)
            return false;

        const span<const u8> css     = image.sections[separator + 1].data;
        const span<const u8> payload = image.sections[separator + 2].data;

        constexpr usz page_bytes  = 4096;
        constexpr usz block_bytes = 32768;

        const usz pages      = paging_size / page_bytes;
        const usz blocks     = (pages + 7) / 8;
        const usz pages_last = pages - 8 * (blocks - 1);
        const usz total      = page_bytes + blocks * block_bytes;

        if (blocks == 0 || blocks >= paging_block_max)
            return false;

        span<u8> host;

        u64 device = 0;

        if (!_rx_dma.region(paging_region, total, host, device))
            return false;

        for (usz index = 0; index < page_bytes; ++index) {
            host[index] = index < css.size() ? css[index] : 0;
        }

        for (usz index = 0; index < payload.size(); ++index) {
            const usz block  = index / block_bytes;
            const usz within = index % block_bytes;

            if (block >= blocks)
                break;

            host[page_bytes + block * block_bytes + within] = payload[index];
        }

        u32 addresses[paging_block_max]{};

        for (usz block = 0; block <= blocks; ++block) {
            const u64 address =
                device + (block == 0 ? 0 : page_bytes + (block - 1) * block_bytes);

            addresses[block] = static_cast<u32>(address >> 12);
        }

        u8 command[paging_block_cmd_bytes];

        build_paging_block_cmd((1u << 9) | (1u << 8) | pages_last, 15,
                               static_cast<u32>(blocks), addresses, blocks + 1, command);

        logs::info("paging blocks=%u last=%u dma=%llx", static_cast<unsigned>(blocks),
                   static_cast<unsigned>(pages_last),
                   static_cast<unsigned long long>(device));
        astia::log::flush();

        if (!send_mvm_command(hcmd_paging_block, 0x1,
                              span<const u8>(command, sizeof command)))
            return false;

        // The UMAC stores the decoded iwl_fw_paging_cmd in DCCM2 (see the
        // SSTIC 2022 Intel Wi-Fi study).  Finding it proves the command was
        // accepted; a missing entry means the paging image was rejected.
        const u32 expected_flags = (1u << 9) | (1u << 8) | pages_last;

        if (_link.grab_nic_access()) {
            constexpr u32 dccm2_base = 0x880000;
            constexpr u32 dccm2_size = 0x8000;
            constexpr usz window     = 1024;

            u32  words[window]{};
            bool found = false;

            for (u32 offset = 0; offset < dccm2_size && !found; offset += window * 4) {
                const u32 remaining = dccm2_size - offset;
                const usz count     = remaining < window * 4 ? remaining / 4 : window;

                if (!_link.read_mem(dccm2_base + offset, words, count))
                    break;

                for (usz index = 0; index + 3 < count; ++index) {
                    if (words[index] != expected_flags || words[index + 1] != 15 ||
                        words[index + 2] != blocks)
                        continue;

                    logs::info("paging struct at %x: %x %x %x addr=%x",
                               static_cast<unsigned>(dccm2_base + offset + index * 4),
                               static_cast<unsigned>(words[index]),
                               static_cast<unsigned>(words[index + 1]),
                               static_cast<unsigned>(words[index + 2]),
                               static_cast<unsigned>(words[index + 3]));

                    found = true;

                    break;
                }
            }

            if (!found)
                logs::error("paging struct not found in DCCM2");

            _link.release_nic_access();
            astia::log::flush();
        }

        return true;
    }

    bool driver::send_mvm_command(u8 cmd, u8 group, span<const u8> payload) {
        if (!_tx.send(cmd, group, payload))
            return false;

        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);
        rx_packet      response;

        for (u32 attempt = 0; attempt < 10; ++attempt) {
            _link.delay(20000);

            while (_rx.next_frame(scratch, response)) {
                logs::info("mvm rx cmd=%x group=%x len=%u",
                           static_cast<unsigned>(response.cmd),
                           static_cast<unsigned>(response.group),
                           static_cast<unsigned>(response.length));

                if (response.cmd == cmd && response.group == group) {
                    if (cmd == hcmd_shared_mem && group == group_shared_mem &&
                        parse_shared_mem_cfg(
                            span<const u8>(response.payload, response.payload_length),
                            _shared_mem))
                        logs::info("smem addr=%x size=%x page=%x page_size=%x rx=%x "
                                   "tx7=%x tx0=%x",
                                   static_cast<unsigned>(_shared_mem.shared_mem_addr),
                                   static_cast<unsigned>(_shared_mem.shared_mem_size),
                                   static_cast<unsigned>(_shared_mem.page_buff_addr),
                                   static_cast<unsigned>(_shared_mem.page_buff_size),
                                   static_cast<unsigned>(_shared_mem.rxfifo_addr),
                                   static_cast<unsigned>(_shared_mem.txfifo_size[7]),
                                   static_cast<unsigned>(_shared_mem.txfifo_size[0]));

                    _tx.reclaim();

                    return true;
                }
            }
        }

        logs::info("mvm cmd=%x group=%x no reply", static_cast<unsigned>(cmd),
                   static_cast<unsigned>(group));
        _tx.reclaim();

        return false;
    }

    bool driver::read_nvm(u16 section, u16 offset, u16 length, span<u8> out,
                          u16& response_offset, u16& returned, u16& section_size,
                          u16& status) {
        u8 request[8]{};

        request[2] = static_cast<u8>(section);
        request[3] = static_cast<u8>(section >> 8);
        request[4] = static_cast<u8>(offset);
        request[5] = static_cast<u8>(offset >> 8);
        request[6] = static_cast<u8>(length);
        request[7] = static_cast<u8>(length >> 8);

        if (!_tx.send(hcmd_nvm_access, 0, span<const u8>(request, sizeof request)))
            return false;

        rx_packet      packet;
        const span<u8> scratch(static_cast<u8*>(_rx_scratch.data()),
                               _rx_scratch.pages() * astia::mm::heap::page_bytes);

        for (u32 attempt = 0; attempt < 2000; ++attempt) {
            if (!_rx.next_frame(scratch, packet)) {
                _link.delay(100);

                continue;
            }

            const bool matched = packet.cmd == hcmd_nvm_access && packet.group == 0;
            if (!matched)
                continue;

            if (packet.payload_length < 8) {
                _tx.reclaim();

                return false;
            }

            response_offset = le16(packet.payload);
            returned        = le16(packet.payload + 2);
            section_size    = le16(packet.payload + 4);
            status          = le16(packet.payload + 6);

            const usz data   = packet.payload_length - 8;
            const usz copied = data < out.size() ? data : out.size();

            for (usz index = 0; index < copied; ++index) {
                out[index] = packet.payload[8 + index];
            }

            _tx.reclaim();

            return true;
        }

        if (_link.grab_nic_access()) {
            logs::info("nvm fail scd sts=%x rd=%x wr=%x",
                       static_cast<unsigned>(_link.read_prph(scd_queue_status_bits(0))),
                       static_cast<unsigned>(_link.read_prph(scd_queue_rdptr(0))),
                       static_cast<unsigned>(_link.read_prph(scd_queue_wrptr(0))));
            _link.release_nic_access();
        }

        return false;
    }

    bool driver::read_nvm_section(u16 section, span<u8> out, u32& total) {
        u32 position = 0;

        total = 0;

        for (u32 guard = 0; guard < 1024; ++guard) {
            if (position >= out.size())
                break;

            const usz room    = out.size() - position;
            const u16 request = room < 2048 ? static_cast<u16>(room) : 2048;

            u16 response_offset = 0;
            u16 returned        = 0;
            u16 section_size    = 0;
            u16 status          = 0;

            if (!read_nvm(section, static_cast<u16>(position), request,
                          span<u8>(out.data() + position, room), response_offset,
                          returned, section_size, status))
                break;

            if (status != 0 || returned == 0)
                break;

            if (section_size != 0)
                total = section_size;

            position = static_cast<u32>(response_offset) + returned;
        }

        total = position;

        return position != 0;
    }

    void driver::detach() {
        if (_published != nullptr) {
            astia::wifi::unregister_device(*_published);

            _published = nullptr;
        }

        _keep_warm.release();
        _nvm_data.release();
        _rx_scratch.release();
        _rx_dma.release();
        (void) _bar.release();

        if (_bus_master && _pci != nullptr)
            (void) astia::hw::pci_disable_bus_master(_pci);

        _bus_master = false;
        _pci        = nullptr;
    }

    bool init() {
        astia::hw::driver_handle handle{};

        return astia::hw::drivers().register_driver(
                   instance, handle, astia::hw::kernel_owner,
                   astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
                       astia::hw::driver_resource_msix |
                       astia::hw::driver_resource_async) == 0;
    }
} // namespace astia::intel8265
