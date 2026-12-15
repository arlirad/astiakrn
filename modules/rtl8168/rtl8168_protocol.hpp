#pragma once

#include <astia/common.hpp>
#include <astia/core/endian.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/regs.hpp>
#include <astia/net.hpp>

#include <stdint.h>

namespace astia::rtl8168 {
    /// RTL8111/8168/8211/8411 share one PCI id; the chip generation is told
    /// apart at runtime from the XID field of TxConfig.
    constexpr u16 pci_vendor_id             = 0x10ec;
    constexpr u16 pci_device_id             = 0x8168;
    constexpr u8  pci_class_network         = 0x02;
    constexpr u8  pci_subclass_ethernet     = 0x00;
    constexpr u8  pci_programming_interface = 0x00;

    /// The register window is BAR2 (4 KiB); BAR0 is the legacy I/O view and
    /// BAR4 holds the MSI-X table.
    constexpr u8  register_bar   = 2;
    constexpr u32 register_bytes = 4096;

    constexpr u32 rx_descriptor_count = 256;
    constexpr u32 tx_descriptor_count = 64;
    constexpr u32 rx_buffer_size      = 2048;
    constexpr u32 rx_max_frame        = 1536 + 16;
    constexpr u32 tx_max_frame        = 8064;

    constexpr unsigned descriptor_align = 256;

    /// XID: chip generation, (TxConfig >> 20) & 0xfcf.  The HID of the
    /// RTL8168H/8111H is 0x541.
    constexpr u32 xid_shift = 20;
    constexpr u32 xid_mask  = 0xfcf;
    constexpr u32 xid_8168h = 0x541;

    constexpr u32 xid_of(u32 tx_config) {
        return (tx_config >> xid_shift) & xid_mask;
    }

    /// Chip generation, decoded the way r8169's table does: mask the XID and
    /// compare against the family value.
    enum class chip : u8 {
        unknown,
        rtl8168e,
        rtl8168h,
    };

    constexpr chip chip_of(u32 xid) {
        if ((xid & 0x7cfu) == xid_8168h)
            return chip::rtl8168h;

        if ((xid & 0x7c8u) == 0x2c0u)
            return chip::rtl8168e;

        return chip::unknown;
    }

    constexpr chip chip_of_tx_config(u32 tx_config) {
        return chip_of(xid_of(tx_config));
    }

    // ChipCmd
    constexpr hw::bits<u8> command_reset{1u << 4};
    constexpr hw::bits<u8> command_receiver_enable{1u << 3};
    constexpr hw::bits<u8> command_transmitter_enable{1u << 2};
    constexpr hw::bits<u8> command_rx_buffer_empty{1u << 0};

    // TxPoll
    constexpr hw::bits<u8> tx_poll_normal_priority{1u << 6};

    // IntrStatus / IntrMask
    constexpr hw::bits<u16> interrupt_system_error{1u << 15};
    constexpr hw::bits<u16> interrupt_pcs_timeout{1u << 14};
    constexpr hw::bits<u16> interrupt_software{1u << 8};
    constexpr hw::bits<u16> interrupt_tx_descriptor_unavailable{1u << 7};
    constexpr hw::bits<u16> interrupt_rx_fifo_overflow{1u << 6};
    constexpr hw::bits<u16> interrupt_link_change{1u << 5};
    constexpr hw::bits<u16> interrupt_rx_overflow{1u << 4};
    constexpr hw::bits<u16> interrupt_tx_error{1u << 3};
    constexpr hw::bits<u16> interrupt_tx_ok{1u << 2};
    constexpr hw::bits<u16> interrupt_rx_error{1u << 1};
    constexpr hw::bits<u16> interrupt_rx_ok{1u << 0};

    constexpr hw::bits<u16> interrupt_rx_tx =
        interrupt_system_error | interrupt_pcs_timeout |
        interrupt_tx_descriptor_unavailable | interrupt_rx_fifo_overflow |
        interrupt_link_change | interrupt_rx_overflow | interrupt_tx_error |
        interrupt_tx_ok | interrupt_rx_error | interrupt_rx_ok;

    // Descriptor bits, shared by the TX and RX rings.
    constexpr hw::bits<u32> descriptor_own{1u << 31};
    constexpr hw::bits<u32> descriptor_ring_end{1u << 30};
    constexpr hw::bits<u32> descriptor_first_fragment{1u << 29};
    constexpr hw::bits<u32> descriptor_last_fragment{1u << 28};

    // RX descriptor status (opts1 after the chip hands the descriptor back).
    using rx_frame_length = hw::field<0, 14, u32>;

    constexpr hw::bits<u32> rx_error_crc{1u << 19};
    constexpr hw::bits<u32> rx_error_runt{1u << 20};
    constexpr hw::bits<u32> rx_error_resource{1u << 21};
    constexpr hw::bits<u32> rx_error_watchdog{1u << 22};
    constexpr hw::bits<u32> rx_errors =
        rx_error_crc | rx_error_runt | rx_error_resource | rx_error_watchdog;

    // Cfg9346 keys.
    constexpr hw::bits<u8> config_unlock{0xc0};
    constexpr hw::bits<u8> config_lock{0x00};

    // MISC
    constexpr u32 rx_dv_gate         = 1u << 19;
    constexpr u32 misc_tx_fifo_reset = 1u << 29;

    // Config5
    constexpr u32 config5_spi_enable = 1u << 3;

    // PHYAR: the classic PHY access for pre-8168G chips.  Bit 31 is the go
    // flag, bits 20-16 the MII register and bits 15-0 the data.
    constexpr u32 phyar_flag      = 1u << 31;
    constexpr u32 phyar_reg_shift = 16;
    constexpr u32 phyar_reg_mask  = 0x1fu;
    constexpr u32 phyar_data_mask = 0xffffu;

    constexpr u32 phyar_write_value(u8 mii_register, u16 value) {
        return phyar_flag | ((mii_register & phyar_reg_mask) << phyar_reg_shift) | value;
    }

    constexpr u32 phyar_read_value(u8 mii_register) {
        return (mii_register & phyar_reg_mask) << phyar_reg_shift;
    }

    // EPHYAR: embedded PHY access used by the 8168E bring-up.
    constexpr u32 ephyar_flag      = 1u << 31;
    constexpr u32 ephyar_reg_shift = 16;
    constexpr u32 ephyar_reg_mask  = 0x1fu;
    constexpr u32 ephyar_data_mask = 0xffffu;

    constexpr u32 ephyar_write_value(u8 ephy_register, u16 value) {
        return ephyar_flag | ((ephy_register & ephyar_reg_mask) << ephyar_reg_shift) |
               value;
    }

    constexpr u32 ephyar_read_value(u8 ephy_register) {
        return (ephy_register & ephyar_reg_mask) << ephyar_reg_shift;
    }

    // PHY access through GPHY_OCP: address field is (0xa400 + 2 * mii reg),
    // bit 31 requests a write and bit 27 a read; the flag clears on completion.
    constexpr u32 phy_ocp_base       = 0xa400;
    constexpr u32 phy_ocp_write_flag = 1u << 31;
    constexpr u32 phy_ocp_read_flag  = 1u << 27;
    constexpr u32 phy_ocp_flag       = 1u << 31;

    constexpr u32 phy_ocp_address(u8 mii_register) {
        return phy_ocp_base + 2u * mii_register;
    }

    constexpr u32 phy_ocp_write_value(u8 mii_register, u16 value) {
        return phy_ocp_write_flag | (phy_ocp_address(mii_register) << 15) | value;
    }

    constexpr u32 phy_ocp_read_value(u8 mii_register) {
        return phy_ocp_read_flag | (phy_ocp_address(mii_register) << 15);
    }

    /// Standard MII registers used during bring-up.
    constexpr u8 mii_bmcr   = 0;
    constexpr u8 mii_bmsr   = 1;
    constexpr u8 mii_phyid1 = 2;
    constexpr u8 mii_phyid2 = 3;
    constexpr u8 mii_anar   = 4;
    constexpr u8 mii_anlpar = 5;
    constexpr u8 mii_gbcr   = 9;
    constexpr u8 mii_gbsr   = 10;
    constexpr u8 mii_gbesr  = 15;

    constexpr hw::bits<u16> bmcr_reset{1u << 15};
    constexpr hw::bits<u16> bmcr_auto_negotiation{1u << 12};
    constexpr hw::bits<u16> bmcr_restart_auto_negotiation{1u << 9};
    constexpr hw::bits<u16> bmsr_link_status{1u << 2};
    constexpr hw::bits<u16> bmsr_auto_negotiation_complete{1u << 5};

    /// C+ TX descriptor: opts1/opts2 then the 64-bit buffer address.
    struct tx_descriptor {
        astia::core::le<u32> opts1{};
        astia::core::le<u32> opts2{};
        astia::core::le<u32> address_low{};
        astia::core::le<u32> address_high{};
    };

    static_assert(sizeof(tx_descriptor) == 16,
                  "the C+ TX descriptor is one 16-byte slot");

    /// C+ RX descriptor: same shape; opts1 carries the status and length on
    /// completion.
    struct rx_descriptor {
        astia::core::le<u32> opts1{};
        astia::core::le<u32> opts2{};
        astia::core::le<u32> address_low{};
        astia::core::le<u32> address_high{};
    };

    static_assert(sizeof(rx_descriptor) == 16,
                  "the C+ RX descriptor is one 16-byte slot");

    constexpr u32 rx_descriptor_opts1(u32 buffer_size, bool ring_end = false) {
        return static_cast<u32>(descriptor_own) |
               (ring_end ? static_cast<u32>(descriptor_ring_end) : 0u) |
               (buffer_size & 0x3fffu);
    }

    constexpr u32 tx_descriptor_opts1(u32 length, bool ring_end = false) {
        return static_cast<u32>(descriptor_own | descriptor_first_fragment |
                                descriptor_last_fragment) |
               (ring_end ? static_cast<u32>(descriptor_ring_end) : 0u) |
               (length & 0xffffu);
    }

    /// The chip clears OWN when it has consumed a descriptor.
    constexpr bool descriptor_completed(u32 opts1) {
        return (opts1 & static_cast<u32>(descriptor_own)) == 0;
    }

    constexpr u32 rx_length(u32 opts1) {
        return rx_frame_length{opts1};
    }

    constexpr bool rx_failed(u32 opts1) {
        return (opts1 & static_cast<u32>(rx_errors)) != 0;
    }

    /// Named, zero-storage view of the register window.
    class rtl8168_regs : public hw::regs {
        public:
        using hw::regs::regs;

        static constexpr astia::hw::reg<0x00, astia::core::le<u32>> id0{};
        static constexpr astia::hw::reg<0x04, astia::core::le<u16>> id4{};
        static constexpr astia::hw::reg<0x08, astia::core::le<u32>> multicast0{};
        static constexpr astia::hw::reg<0x20, astia::core::le<u32>> tx_descriptor_low{};
        static constexpr astia::hw::reg<0x24, astia::core::le<u32>> tx_descriptor_high{};
        static constexpr astia::hw::reg<0x37, astia::core::le<u8>>  command{};
        static constexpr astia::hw::reg<0x38, astia::core::le<u8>>  tx_poll{};
        static constexpr astia::hw::reg<0x3c, astia::core::le<u16>> interrupt_mask{};
        static constexpr astia::hw::reg<0x3e, astia::core::le<u16>> interrupt_status{};
        static constexpr astia::hw::reg<0x40, astia::core::le<u32>> tx_config{};
        static constexpr astia::hw::reg<0x44, astia::core::le<u32>> rx_config{};
        static constexpr astia::hw::reg<0x50, astia::core::le<u8>>  config9346{};
        static constexpr astia::hw::reg<0x56, astia::core::le<u8>>  config5{};
        static constexpr astia::hw::reg<0x60, astia::core::le<u32>> phy_access{};
        static constexpr astia::hw::reg<0x80, astia::core::le<u32>> ephy_access{};
        static constexpr astia::hw::reg<0x6c, astia::core::le<u16>> phy_status{};
        static constexpr astia::hw::reg<0xb8, astia::core::le<u32>> gphy_ocp{};
        static constexpr astia::hw::reg<0xda, astia::core::le<u16>> rx_max_size{};
        static constexpr astia::hw::reg<0xe0, astia::core::le<u16>> c_plus_command{};
        static constexpr astia::hw::reg<0xe4, astia::core::le<u32>> rx_descriptor_low{};
        static constexpr astia::hw::reg<0xe8, astia::core::le<u32>> rx_descriptor_high{};
        static constexpr astia::hw::reg<0xf0, astia::core::le<u32>> misc{};
    };

    static_assert(sizeof(rtl8168_regs) == sizeof(void*),
                  "the named register map adds no storage");

    inline bool pci_match(const astia::hw::pci_device* device) {
        return device != nullptr && device->vendor_id == pci_vendor_id &&
               device->device_id == pci_device_id &&
               device->class_code == pci_class_network &&
               device->subclass == pci_subclass_ethernet &&
               device->programming_interface == pci_programming_interface &&
               device->bar_count > register_bar && device->bars[register_bar].present &&
               !device->bars[register_bar].io;
    }
} // namespace astia::rtl8168
