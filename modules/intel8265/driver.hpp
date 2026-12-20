#pragma once

#include <astia/core/task.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/pci.hpp>

#include "alive.hpp"
#include "dma.hpp"
#include "mvm.hpp"
#include "platform.hpp"
#include "rx.hpp"
#include "transport.hpp"
#include "tx.hpp"
#include "wifi.hpp"

namespace astia::intel8265 {
    /// BAR0 window plus the arch timer for the transport.
    class pcie_platform final : public platform {
        public:
        void attach(astia::hw::pci_mmio_region& bar);

        astia::u32 read32(astia::u32 offset) override;
        void       write32(astia::u32 offset, astia::u32 value) override;
        void       udelay(astia::u32 microseconds) override;

        private:
        volatile astia::u8* _base = nullptr;
    };

    /// The radio as seen by the Wi-Fi control plane.  Scan and association
    /// arrive with the mvm command interface; for now it only reports itself.
    class radio final : public astia::wifi::device {
        public:
        const char* name() const override {
            return "iwl8265";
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

    /// PCI driver for the Intel 8265.  It owns BAR0, brings the MAC up and
    /// publishes the radio to the Wi-Fi control plane.
    class driver final : public astia::hw::driver {
        public:
        const char* name() const override;
        bool        match(const astia::hw::device_info& info) const override;

        astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override;
        astia::core::task<astia::i64> start(const astia::hw::device_info& info) override;
        astia::core::task<void>       stop(const astia::hw::device_info& info) override;
        astia::core::task<void>       remove(const astia::hw::device_info& info) override;

        private:
        void detach();
        bool collect_alive(alive_data& out);
        void log_device_state(const char* tag);
        void log_power_state(const char* tag);
        void log_scd_state(const char* tag);
        bool send_mvm_command(u8 cmd, u8 group, span<const u8> payload);
        bool send_paging(const firmware_image& image, u32 paging_size);
        bool read_nvm(u16 section, u16 offset, u16 length, span<u8> out,
                      u16& response_offset, u16& returned, u16& section_size,
                      u16& status);
        bool read_nvm_section(u16 section, span<u8> out, u32& total);

        astia::hw::pci_mmio_region _bar;
        astia::hw::pci_device*     _pci        = nullptr;
        bool                       _bus_master = false;
        pcie_platform              _platform;
        shared_mem_cfg             _shared_mem;
        transport                  _link{_platform};
        astia::mm::dma_buffer      _keep_warm;
        astia::mm::dma_buffer      _rx_scratch;
        astia::mm::dma_buffer      _nvm_data;
        kernel_dma_regions         _rx_dma;
        rx_queue                   _rx{_link, _rx_dma};
        tx_queue                   _tx{_link, _rx_dma};
        radio                      _radio;
        astia::wifi::device*       _published = nullptr;
    };

    /// Register the PCI driver.  Called from the wifi module entrypoint.
    bool init();
} // namespace astia::intel8265
