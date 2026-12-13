#include "driver.hpp"

#include <astia/arch/timer.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/heap.hpp>
#include <astia/module.hpp>

#include "dma.hpp"
#include "firmware.hpp"
#include "firmware_loader.hpp"
#include "registers.hpp"
#include "rx.hpp"

namespace {
    using logs = astia::log::context<"intel8265">;
} // namespace

namespace astia::intel8265 {
    namespace {
        constexpr astia::u16 intel_vendor  = 0x8086;
        constexpr astia::u16 wireless_8265 = 0x24fd;

        constexpr char       firmware_path[]    = "/firmware/iwlwifi-8265-36.ucode";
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

        if (!_keep_warm.allocate(1, true)) {
            logs::error("keep-warm allocation failed");
            detach();

            co_return -ENOMEM;
        }

        _link.write(fh_kw_mem_addr, static_cast<astia::u32>(_keep_warm.physical() >> 4));

        if (_link.grab_nic_access()) {
            _link.write_prph(scd_gp_ctrl,
                             scd_gp_ctrl_auto_active | scd_gp_ctrl_enable_31q);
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

        _link.enable_fw_load();

        logs::info("fw load armed gp_cntrl=%x gp1=%x",
                   static_cast<unsigned>(_link.read(csr_gp_cntrl)),
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp1)));
        astia::log::flush();

        kernel_dma_allocator dma;
        firmware_loader      loader(_link, dma);

        if (!loader.load(parsed.init)) {
            logs::error("init firmware upload failed");
            detach();

            co_return -EIO;
        }

        logs::info("init firmware uploaded sections=%u",
                   static_cast<unsigned>(parsed.init.count));
        astia::log::flush();

        const bool alive = _link.wait_alive();

        logs::info("alive=%d gp1=%x gp2=%x int=%x", alive ? 1 : 0,
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp1)),
                   static_cast<unsigned>(_link.read(csr_ucode_drv_gp2)),
                   static_cast<unsigned>(_link.read(csr_int)));
        astia::log::flush();

        if (alive) {
            rx_packet packet;

            bool received = _rx.next(packet);

            for (astia::u32 attempt = 0; attempt < 100 && !received; ++attempt) {
                _link.delay(100);

                received = _rx.next(packet);
            }

            if (received) {
                logs::info("rx cmd=%x group=%x len=%u", packet.cmd, packet.group,
                           static_cast<unsigned>(packet.length));

                for (astia::usz index = 0; index < packet.payload_length && index < 8;
                     ++index) {
                    logs::info("  payload[%u]=%x", static_cast<unsigned>(index),
                               static_cast<unsigned>(packet.payload[index]));
                }

                _rx.release();
            }
            else {
                logs::info("no rx frame: closed=%u buffer0=%x int=%x fh=%x",
                           static_cast<unsigned>(_rx.closed_index()),
                           static_cast<unsigned>(_rx.buffer_word(0)),
                           static_cast<unsigned>(_link.read(csr_int)),
                           static_cast<unsigned>(_link.read(csr_fh_int_status)));

                astia::usz busy       = 0;
                astia::usz first_busy = 0;
                astia::u32 first_word = 0;

                for (astia::usz index = 0; index < rx_queue_size; ++index) {
                    const astia::u32 word = _rx.buffer_word(index);
                    if (word == 0)
                        continue;

                    if (busy == 0) {
                        first_busy = index;
                        first_word = word;
                    }

                    ++busy;
                }

                logs::info("rx buffers busy=%u first=%u word=%x rssr=%x",
                           static_cast<unsigned>(busy), static_cast<unsigned>(first_busy),
                           static_cast<unsigned>(first_word),
                           static_cast<unsigned>(_link.read(fh_mem_rssr_rx_status_reg)));

                logs::info("dma rbd=%llx stts=%llx buf=%llx",
                           static_cast<unsigned long long>(_rx.rbd_address()),
                           static_cast<unsigned long long>(_rx.status_address()),
                           static_cast<unsigned long long>(_rx.buffers_address()));

                if (_link.grab_nic_access()) {
                    logs::info(
                        "cpu1=%x cpu2=%x pd=%x sec=%x",
                        static_cast<unsigned>(_link.read_prph(prph_sb_cpu1_status)),
                        static_cast<unsigned>(_link.read_prph(prph_sb_cpu2_status)),
                        static_cast<unsigned>(_link.read_prph(prph_arc1_pd_status)),
                        static_cast<unsigned>(_link.read_prph(prph_secondary_state)));
                    _link.release_nic_access();
                }

                logs::info("rx regs rdptr=%x wptr=%x rbd_base=%x stts=%x cfg=%x",
                           static_cast<unsigned>(_link.read(fh_rscsr_chnl0_rdptr)),
                           static_cast<unsigned>(_link.read(fh_rscsr_chnl0_wptr)),
                           static_cast<unsigned>(_link.read(fh_rscsr_chnl0_rbdcb_base)),
                           static_cast<unsigned>(_link.read(fh_rscsr_chnl0_stts_wptr)),
                           static_cast<unsigned>(_link.read(fh_mem_rcsr_chnl0_config)));
            }

            astia::log::flush();
        }

        if (!astia::wifi::register_device(_radio)) {
            detach();

            co_return -ENODEV;
        }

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

    void driver::detach() {
        if (_published != nullptr) {
            astia::wifi::unregister_device(*_published);

            _published = nullptr;
        }

        _keep_warm.release();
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
