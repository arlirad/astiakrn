#include "driver.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/di/context.hpp>
#include <astia/error.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/heap.hpp>
#include <astia/module.hpp>

#include "efuse.hpp"
#include "loader.hpp"
#include "mac_init.hpp"
#include "phy_init.hpp"
#include "registers.hpp"

namespace {
    using logs = astia::log::context<"rtl8188cu">;

    class arch_delay final : public astia::rtl8188cu::delay {
        public:
        void microseconds(astia::u32 value) override {
            const astia::u64 span_ns = static_cast<astia::u64>(value) * 1000u;

            if (span_ns == 0)
                return;

            // No timer source yet: timer_ns() would never advance.
            if (astia::arch::timer_resolution_ns() == 0) {
                for (astia::u32 spin = 0; spin < value * 8u; ++spin) {
                    astia::arch::cpu::relax();
                }

                return;
            }

            const astia::u64 start = astia::arch::timer_ns();

            while (astia::arch::timer_ns() - start < span_ns) {
                astia::arch::cpu::relax();
            }
        }

        void milliseconds(astia::u32 value) override {
            const astia::u32 hz = astia::arch::timer_hz();

            if (hz == 0) {
                for (astia::u32 spin = 0; spin < value * 4000u; ++spin) {
                    astia::arch::cpu::relax();
                }

                return;
            }

            const astia::u64 ticks = (static_cast<astia::u64>(hz) * value + 999u) / 1000u;
            const astia::u64 deadline =
                astia::arch::timer_ticks() + (ticks == 0 ? 1 : ticks);

            while (astia::arch::timer_ticks() < deadline) {
                astia::arch::cpu::relax();
            }
        }
    };

    arch_delay wait_impl;

    constexpr char firmware_path[] = "/mod/firmware/rtl8192cufw.bin";
    // Four MCU pages plus the 32-byte header.
    constexpr astia::usz firmware_pages = 5;
} // namespace

namespace astia::rtl8188cu {
    const char* driver::name() const {
        return "rtl8188cu";
    }

    bool driver::match(const astia::hw::device_info& info) const {
        if (info.bus() != astia::hw::bus_kind::usb ||
            info.type_tag() != astia::hw::usb_function::tag())
            return false;

        const auto& function = static_cast<const astia::hw::usb_function&>(info);

        // The function host is the transfer view the driver runs on; a
        // controller that publishes only a topology node is not enough.
        if (function.host() == nullptr)
            return false;

        // RTL8188CU/RTL8192CU family (0bda:8176 is the tablet's module).
        return function.vendor_id == 0x0bda && function.product_id == 0x8176;
    }

    astia::core::task<astia::i64> driver::probe(const astia::hw::device_info& info) {
        const auto& function = static_cast<const astia::hw::usb_function&>(info);

        _host = function.host();

        if (_host == nullptr)
            co_return -ENODEV;

        // The data path needs one bulk pair; refuse the bind otherwise.
        bool bulk_in = false;

        _out_endpoints = 0;

        astia::hw::usb_endpoint_info endpoint{};

        for (astia::usz index = 0; index < _host->endpoint_count(); ++index) {
            if (!_host->endpoint_at(index, endpoint) ||
                endpoint.type != astia::hw::usb_transfer_type::bulk)
                continue;

            if (endpoint.direction == astia::hw::usb_direction::in)
                bulk_in = true;
            else
                ++_out_endpoints;
        }

        if (!bulk_in || _out_endpoints == 0)
            co_return -ENODEV;

        // Two bulk OUT endpoints is the common layout: high and low queue.
        // A single one maps everything onto the high queue.
        _queue_select = _out_endpoints >= 2 ? tx_sele_hq | tx_sele_lq : tx_sele_hq;

        // The MCU cannot run without its image: refuse the bind instead of
        // driving a dead chip.  The module still loads (hwsim and the other
        // radios keep working), and the device stays pending so a later
        // rebind can pick it up once the firmware file is in the image.
        if (!_firmware.valid()) {
            logs::error("firmware missing at %s - not binding", firmware_path);

            co_return -ENOENT;
        }

        co_return 0;
    }

    astia::core::task<astia::i64> driver::start(const astia::hw::device_info& info) {
        (void) info;

        if (!bring_up())
            co_return -EIO;

        // The data path needs a usable address; without one there is nothing
        // to attach to the network, so refuse the bind.
        if (!valid_mac(_efuse.mac)) {
            logs::error("no usable MAC address - not registering the radio");
            detach();

            co_return -ENODEV;
        }

        if (!astia::wifi::register_device(_radio)) {
            detach();

            co_return -ENOSPC;
        }

        _published = true;

        logs::info("radio registered");

        co_return 0;
    }

    astia::core::task<void> driver::stop(const astia::hw::device_info& info) {
        (void) info;

        co_return astia::error_t::enone;
    }

    astia::core::task<void> driver::remove(const astia::hw::device_info& info) {
        (void) info;

        detach();

        co_return astia::error_t::enone;
    }

    bool driver::power_on() {
        // 1. Wait for the power-on autoload.
        u16 value16 = 0;

        for (u32 spin = 0; spin <= 100; ++spin) {
            if (!read16(_io, reg_aps_fsmco, value16))
                return false;

            if ((value16 & pfm_aldn) != 0)
                break;

            if (spin == 100) {
                logs::error("autoload did not finish");

                return false;
            }
        }

        // 2. Unlock the ISO/clock/power registers.
        if (!write8(_io, reg_rsv_ctrl, 0x00))
            return false;

        // 3. Enable the SPS PWM block and, when the 1.2 V LDO is off, power it
        // and drop the digital isolation.
        if (!write8(_io, reg_sps0_ctrl, 0x2b))
            return false;

        wait_impl.milliseconds(1);

        u8 value8 = 0;

        if (!read8(_io, reg_ldov12d_ctrl, value8))
            return false;

        if ((value8 & ldv12_en) == 0) {
            if (!write8(_io, reg_ldov12d_ctrl, static_cast<u8>(value8 | ldv12_en)))
                return false;

            wait_impl.milliseconds(1);

            if (!read8(_io, reg_sys_iso_ctrl, value8))
                return false;

            if (!write8(_io, reg_sys_iso_ctrl, static_cast<u8>(value8 & ~iso_md2pp)))
                return false;
        }

        // 4. Let the MAC turn on by itself.
        if (!read16(_io, reg_aps_fsmco, value16))
            return false;

        if (!write16(_io, reg_aps_fsmco, static_cast<u16>(value16 | apfm_onmac)))
            return false;

        for (u32 spin = 0; spin <= 1000; ++spin) {
            if (!read16(_io, reg_aps_fsmco, value16))
                return false;

            if ((value16 & apfm_onmac) == 0)
                break;

            if (spin == 1000) {
                logs::error("MAC auto-on timeout");

                return false;
            }
        }

        // 5. Radio, GPIO and LED on, then release the RF digital isolation.
        if (!write16(_io, reg_aps_fsmco, 0x0812))
            return false;

        if (!read16(_io, reg_sys_iso_ctrl, value16))
            return false;

        if (!write16(_io, reg_sys_iso_ctrl, static_cast<u16>(value16 & ~iso_dior)))
            return false;

        // 6. Wait for the analog power domain to settle.
        u8 apsd = 0;

        if (!read8(_io, reg_apsd_ctrl, apsd))
            return false;

        if (!write8(_io, reg_apsd_ctrl, static_cast<u8>(apsd & ~(1u << 6))))
            return false;

        for (u32 spin = 0; spin < 200; ++spin) {
            if (!read8(_io, reg_apsd_ctrl, apsd))
                return false;

            if ((apsd & (1u << 7)) == 0)
                break;
        }

        // 7. Enable the MAC DMA, WMAC, scheduler and security blocks.
        if (!read16(_io, reg_cr, value16))
            return false;

        value16 =
            static_cast<u16>(value16 | hci_txdma_en | hci_rxdma_en | txdma_en | rxdma_en |
                             protocol_en | schedule_en | mactxen | macrxen | ensec);

        return write16(_io, reg_cr, value16);
    }

    bool driver::read_chip() {
        u32 sys_cfg = 0;
        u32 hpon    = 0;

        if (!read32(_io, reg_sys_cfg, sys_cfg) || !read32(_io, reg_hpon_fsm, hpon))
            return false;

        _chip = decode_chip_version(sys_cfg, hpon);

        logs::info("chip %s sys_cfg=%x hpon=%x test=%d umc=%d b_cut=%d", chip_name(_chip),
                   static_cast<unsigned>(sys_cfg), static_cast<unsigned>(hpon),
                   _chip.test_chip ? 1 : 0, _chip.umc ? 1 : 0, _chip.b_cut ? 1 : 0);

        return _chip.valid();
    }

    bool driver::download_firmware() {
        if (!_firmware.valid()) {
            logs::error("no firmware image - cannot start the MCU");

            return false;
        }

        firmware_loader loader(_io, wait_impl);
        loader_error    error = loader_error::none;

        if (!loader.download(_firmware, error)) {
            logs::error("firmware download failed: %s", loader_error_name(error));

            return false;
        }

        logs::info("firmware ready size=%u version=%x",
                   static_cast<unsigned>(_firmware.size()),
                   static_cast<unsigned>(_firmware.header.version));

        return true;
    }

    bool driver::bring_up() {
        if (_host == nullptr || !_io.open(*_host)) {
            logs::error("USB register transport unavailable");

            return false;
        }

        if (!power_on()) {
            logs::error("power-on sequence failed");
            _io.close();

            return false;
        }

        if (!read_chip()) {
            _io.close();

            return false;
        }

        const mac_options options{_chip, _out_endpoints, _queue_select};

        if (!init_mac(_io, options)) {
            logs::error("MAC init failed");
            _io.close();

            return false;
        }

        if (!download_firmware()) {
            _io.close();

            return false;
        }

        if (!init_phy_mac(_io, wait_impl) || !init_phy_bb(_io, wait_impl) ||
            !init_phy_rf(_io, wait_impl)) {
            logs::error("PHY init failed");
            _io.close();

            return false;
        }

        if (!read_efuse_info(_io, wait_impl, _efuse)) {
            logs::error("EFUSE read failed");
            _io.close();

            return false;
        }

        if (_efuse.autoload_failed || !valid_mac(_efuse.mac))
            logs::info("EFUSE autoload failed=%d no usable MAC",
                       _efuse.autoload_failed ? 1 : 0);
        else
            logs::info("EFUSE mac=%x:%x:%x:%x:%x:%x version=%x", _efuse.mac[0],
                       _efuse.mac[1], _efuse.mac[2], _efuse.mac[3], _efuse.mac[4],
                       _efuse.mac[5], static_cast<unsigned>(_efuse.version));

        // The data path follows in the next slices.

        return true;
    }

    void driver::detach() {
        if (_published) {
            astia::wifi::unregister_device(_radio);

            _published = false;
        }

        _io.close();

        _host = nullptr;
    }

    astia::core::task<bool> driver::load_firmware() {
        _firmware = {};

        if (!_firmware_raw.allocate(firmware_pages, true))
            co_return false;

        const astia::u32 capacity =
            static_cast<astia::u32>(_firmware_raw.pages() * astia::mm::heap::page_bytes);

        const auto result = co_await astia::module::read_registered(
            firmware_path, _firmware_raw.data(), capacity, 0);

        const astia::i64 loaded = result ? result.value : 0;

        if (loaded <= 0) {
            logs::info("firmware %s not available rc=%d", firmware_path,
                       static_cast<int>(loaded));
            _firmware_raw.release();

            co_return true; // the module loads; the driver refuses to bind
        }

        if (loaded == static_cast<astia::i64>(capacity)) {
            // The buffer is sized above the largest legal image, so a full
            // read means the file was truncated and cannot be trusted.
            logs::error("firmware %s larger than %u bytes", firmware_path,
                        static_cast<unsigned>(capacity));
            _firmware_raw.release();

            co_return true;
        }

        firmware_error error = firmware_error::none;

        const span<const u8> raw(static_cast<const u8*>(_firmware_raw.data()),
                                 static_cast<astia::usz>(loaded));

        if (!parse_firmware(raw, _firmware, error)) {
            // A bad image must not take the whole Wi-Fi module down; the USB
            // driver simply has nothing to download and refuses to bind.
            logs::error("firmware parse failed: %s", firmware_error_name(error));
            _firmware_raw.release();

            co_return true;
        }

        logs::info("firmware loaded bytes=%u pages=%u ramcode=%u",
                   static_cast<unsigned>(_firmware.size()),
                   static_cast<unsigned>(firmware_page_count(_firmware)),
                   static_cast<unsigned>(_firmware.header.ramcode_size));

        co_return true;
    }

    driver instance;

    astia::core::task<bool> init() {
        // Load the firmware before the driver becomes visible: a probe can
        // bind the moment the registration lands, and without an image it
        // would refuse with nothing left to re-probe it.
        const auto loaded = co_await instance.load_firmware();

        if (!loaded || !loaded.value)
            co_return false;

        astia::hw::driver_handle handle{};

        co_return astia::di::current()
                .resolve<astia::hw::driver_registry>()
                ->register_driver(instance, handle, astia::hw::kernel_owner) == 0;
    }
} // namespace astia::rtl8188cu
