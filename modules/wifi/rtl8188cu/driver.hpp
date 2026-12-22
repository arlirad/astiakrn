#pragma once

#include <astia/core/task.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/usb.hpp>

#include "../wifi.hpp"
#include "chip.hpp"
#include "efuse.hpp"
#include "firmware.hpp"
#include "mac_init.hpp"
#include "transport.hpp"

namespace astia::rtl8188cu {
    /// The radio as seen by the Wi-Fi control plane.  Scan, association and
    /// the data path arrive with the MAC/BB/RF bring-up; until then it only
    /// reports itself.
    class radio final : public astia::wifi::device {
        public:
        const char* name() const override {
            return "rtl8188cu";
        }

        bool scan() override {
            return false;
        }

        astia::usz scan_results(astia::wifi::bss_info* out,
                                astia::usz             capacity) override {
            (void) out;
            (void) capacity;

            return 0;
        }

        bool connect(const char* ssid, const char* passphrase) override {
            (void) ssid;
            (void) passphrase;

            return false;
        }

        bool disconnect() override {
            return false;
        }

        bool connected() const override {
            return false;
        }
    };

    /// USB class driver for the RTL8188CU/RTL8192CU family.  It binds the
    /// vendor-specific function the USB host publishes, brings the chip up
    /// (power-on, firmware, MAC) and registers the radio with the Wi-Fi
    /// control plane.
    class driver final : public astia::hw::driver {
        public:
        const char* name() const override;

        bool match(const astia::hw::device_info& info) const override;

        astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override;
        astia::core::task<astia::i64> start(const astia::hw::device_info& info) override;
        astia::core::task<void>       stop(const astia::hw::device_info& info) override;
        astia::core::task<void>       remove(const astia::hw::device_info& info) override;

        /// Read the firmware file the download will use.  Runs from the wifi
        /// module entrypoint, where file I/O may suspend; the driver start
        /// path runs inside the USB bind and cannot wait for a completion.
        astia::core::task<bool> load_firmware();

        private:
        bool power_on();
        bool read_chip();
        bool download_firmware();
        bool bring_up();
        void detach();

        astia::hw::usb_function_host* _host = nullptr;
        chip_version                  _chip{};
        efuse_info                    _efuse{};
        u8                            _out_endpoints = 0;
        u8                            _queue_select  = tx_sele_hq | tx_sele_lq;
        usb_register_io               _io{};
        radio                         _radio{};
        astia::mm::dma_buffer         _firmware_raw{};
        firmware_image                _firmware{};
        bool                          _published = false;
    };

    /// Register the USB class driver and load the firmware image it will
    /// download.  Runs in the module entrypoint, where file I/O can suspend.
    astia::core::task<bool> init();
} // namespace astia::rtl8188cu
