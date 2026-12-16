#pragma once

#include <astia/common.hpp>
#include <astia/core/endian.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/regs.hpp>
#include <astia/net.hpp>

#include <stdint.h>

namespace astia::e1000e {
    constexpr u16 pci_vendor_id         = 0x8086;
    constexpr u8  pci_class_network     = 0x02;
    constexpr u8  pci_subclass_ethernet = 0x00;

    /// PCI device ids of the e1000e family this driver knows about.
    /// 0x10d3 is the 82574L QEMU emulates; the rest are common I219 variants.
    constexpr u16 pci_device_82574l   = 0x10d3;
    constexpr u16 pci_device_i219_lm  = 0x15d7;
    constexpr u16 pci_device_i219_v   = 0x15d8;
    constexpr u16 pci_device_i219_lm2 = 0x15df;
    constexpr u16 pci_device_i219_lm3 = 0x156f;
    constexpr u16 pci_device_i219_v2  = 0x15b8;

    constexpr bool supported_device(u16 device_id) {
        return device_id == pci_device_82574l || device_id == pci_device_i219_lm ||
               device_id == pci_device_i219_v || device_id == pci_device_i219_lm2 ||
               device_id == pci_device_i219_lm3 || device_id == pci_device_i219_v2;
    }

    constexpr u8 register_bar = 0;

    constexpr u32 rx_descriptor_count = 256;
    constexpr u32 tx_descriptor_count = 64;
    constexpr u32 rx_buffer_size      = 2048;
    constexpr u32 tx_max_frame        = 1518 + 4;

    constexpr unsigned descriptor_align = 16;

    // CTRL / STATUS
    constexpr hw::bits<u32> ctrl_reset{1u << 26};
    constexpr hw::bits<u32> ctrl_set_link_up{1u << 6};
    constexpr hw::bits<u32> ctrl_auto_speed_detect{1u << 5};
    constexpr hw::bits<u32> ctrl_force_speed{1u << 11};
    constexpr hw::bits<u32> ctrl_force_duplex{1u << 12};
    constexpr hw::bits<u32> status_link_up{1u << 1};

    // RCTL
    constexpr hw::bits<u32> rctl_enable{1u << 1};
    constexpr hw::bits<u32> rctl_store_bad_packets{1u << 2};
    constexpr hw::bits<u32> rctl_unicast_promiscuous{1u << 3};
    constexpr hw::bits<u32> rctl_multicast_promiscuous{1u << 4};
    constexpr hw::bits<u32> rctl_broadcast_accept{1u << 15};
    constexpr hw::bits<u32> rctl_strip_ethernet_crc{1u << 26};
    constexpr u32           rctl_buffer_2048      = 0u << 16;
    constexpr u32           rctl_multicast_offset = 12u << 12;

    // TCTL
    constexpr hw::bits<u32> tctl_enable{1u << 1};
    constexpr hw::bits<u32> tctl_pad_short_packets{1u << 3};
    constexpr u32           tctl_collision_threshold = 0x10u << 4;
    constexpr u32           tctl_collision_distance  = 0x40u << 12;

    // Interrupt cause / mask bits
    constexpr hw::bits<u32> interrupt_tx_descriptor_written{1u << 0};
    constexpr hw::bits<u32> interrupt_link_status_change{1u << 2};
    constexpr hw::bits<u32> interrupt_rx_sequence_error{1u << 3};
    constexpr hw::bits<u32> interrupt_rx_descriptor_min_threshold{1u << 4};
    constexpr hw::bits<u32> interrupt_receiver_overrun{1u << 6};
    constexpr hw::bits<u32> interrupt_rx_timer{1u << 7};

    constexpr hw::bits<u32> interrupt_rx_tx =
        interrupt_tx_descriptor_written | interrupt_link_status_change |
        interrupt_rx_sequence_error | interrupt_rx_descriptor_min_threshold |
        interrupt_receiver_overrun | interrupt_rx_timer;

    // Legacy TX descriptor command/status
    constexpr u32 tx_cmd_end_of_packet      = 0x01000000u;
    constexpr u32 tx_cmd_insert_fcs         = 0x02000000u;
    constexpr u32 tx_cmd_report_status      = 0x08000000u;
    constexpr u32 tx_status_descriptor_done = 0x01u;

    // Legacy RX descriptor status/errors
    constexpr u8 rx_status_descriptor_done = 0x01;
    constexpr u8 rx_status_end_of_packet   = 0x02;
    constexpr u8 rx_error_ce               = 0x01;
    constexpr u8 rx_error_se               = 0x02;
    constexpr u8 rx_error_seq              = 0x04;
    constexpr u8 rx_error_cxe              = 0x08;
    constexpr u8 rx_error_rxe              = 0x10;

    // MDIC (PHY access)
    constexpr u32 mdic_data_mask  = 0xffffu;
    constexpr u32 mdic_reg_shift  = 16;
    constexpr u32 mdic_reg_mask   = 0x1fu;
    constexpr u32 mdic_phy_shift  = 21;
    constexpr u32 mdic_op_write   = 0x04000000u;
    constexpr u32 mdic_op_read    = 0x08000000u;
    constexpr u32 mdic_ready      = 0x10000000u;
    constexpr u32 mdic_error_bits = 0x40000000u;

    constexpr u32 mdic_read_value(u8 mii_register, u8 phy_address = 1) {
        return mdic_op_read |
               ((static_cast<u32>(phy_address) & 0x1fu) << mdic_phy_shift) |
               ((static_cast<u32>(mii_register) & mdic_reg_mask) << mdic_reg_shift);
    }

    constexpr u32 mdic_write_value(u8 mii_register, u16 value, u8 phy_address = 1) {
        return mdic_op_write |
               ((static_cast<u32>(phy_address) & 0x1fu) << mdic_phy_shift) |
               ((static_cast<u32>(mii_register) & mdic_reg_mask) << mdic_reg_shift) |
               value;
    }

    // Standard MII registers.
    constexpr u8 mii_bmcr   = 0;
    constexpr u8 mii_bmsr   = 1;
    constexpr u8 mii_phyid1 = 2;
    constexpr u8 mii_phyid2 = 3;

    constexpr hw::bits<u16> bmcr_reset{1u << 15};
    constexpr hw::bits<u16> bmcr_auto_negotiation{1u << 12};
    constexpr hw::bits<u16> bmcr_restart_auto_negotiation{1u << 9};
    constexpr hw::bits<u16> bmsr_link_status{1u << 2};

    /// Legacy RX descriptor: 16 bytes.
    struct rx_descriptor {
        astia::core::le<u32> buffer_low{};
        astia::core::le<u32> buffer_high{};
        astia::core::le<u16> length{};
        astia::core::le<u16> checksum{};
        u8                   status{};
        u8                   errors{};
        astia::core::le<u16> special{};
    };

    static_assert(sizeof(rx_descriptor) == 16,
                  "the legacy RX descriptor is one 16-byte slot");

    /// Legacy TX descriptor: 16 bytes.
    struct tx_descriptor {
        astia::core::le<u32> buffer_low{};
        astia::core::le<u32> buffer_high{};
        astia::core::le<u16> length{};
        u8                   checksum_offset{};
        u8                   command{};
        u8                   status{};
        u8                   checksum_start{};
        astia::core::le<u16> special{};
    };

    static_assert(sizeof(tx_descriptor) == 16,
                  "the legacy TX descriptor is one 16-byte slot");

    constexpr u32 tx_descriptor_command(u32 length) {
        return tx_cmd_end_of_packet | tx_cmd_insert_fcs | tx_cmd_report_status |
               (length & 0xffffu);
    }

    /// The descriptor length lives in the low 16 bits of the second dword.
    constexpr u16 tx_descriptor_length(u32 command_and_length) {
        return static_cast<u16>(command_and_length & 0xffffu);
    }

    constexpr bool tx_descriptor_completed(u8 status) {
        return (status & tx_status_descriptor_done) != 0;
    }

    constexpr bool rx_descriptor_completed(u8 status) {
        return (status & rx_status_descriptor_done) != 0;
    }

    constexpr bool rx_descriptor_failed(u8 errors) {
        return (errors & (rx_error_ce | rx_error_se | rx_error_seq | rx_error_cxe |
                          rx_error_rxe)) != 0;
    }

    /// Named, zero-storage view of the register window (queue 0 of each set).
    class e1000e_regs : public hw::regs {
        public:
        using hw::regs::regs;

        static constexpr astia::hw::reg<0x00000, astia::core::le<u32>> ctrl{};
        static constexpr astia::hw::reg<0x00008, astia::core::le<u32>> status{};
        static constexpr astia::hw::reg<0x00014, astia::core::le<u32>> eeprom_read{};
        static constexpr astia::hw::reg<0x00018, astia::core::le<u32>> ctrl_ext{};
        static constexpr astia::hw::reg<0x00020, astia::core::le<u32>> mdi_control{};
        static constexpr astia::hw::reg<0x000c0, astia::core::le<u32>> interrupt_cause{};
        static constexpr astia::hw::reg<0x000c4, astia::core::le<u32>>
            interrupt_throttle{};
        static constexpr astia::hw::reg<0x000c8, astia::core::le<u32>> interrupt_set{};
        static constexpr astia::hw::reg<0x000d0, astia::core::le<u32>>
            interrupt_mask_set{};
        static constexpr astia::hw::reg<0x000d8, astia::core::le<u32>>
            interrupt_mask_clear{};
        static constexpr astia::hw::reg<0x00100, astia::core::le<u32>> rx_control{};
        static constexpr astia::hw::reg<0x00400, astia::core::le<u32>> tx_control{};
        static constexpr astia::hw::reg<0x02800, astia::core::le<u32>>
            rx_descriptor_low{};
        static constexpr astia::hw::reg<0x02804, astia::core::le<u32>>
            rx_descriptor_high{};
        static constexpr astia::hw::reg<0x02808, astia::core::le<u32>>
            rx_descriptor_length{};
        static constexpr astia::hw::reg<0x02810, astia::core::le<u32>>
            rx_descriptor_head{};
        static constexpr astia::hw::reg<0x02818, astia::core::le<u32>>
            rx_descriptor_tail{};
        static constexpr astia::hw::reg<0x03800, astia::core::le<u32>>
            tx_descriptor_low{};
        static constexpr astia::hw::reg<0x03804, astia::core::le<u32>>
            tx_descriptor_high{};
        static constexpr astia::hw::reg<0x03808, astia::core::le<u32>>
            tx_descriptor_length{};
        static constexpr astia::hw::reg<0x03810, astia::core::le<u32>>
            tx_descriptor_head{};
        static constexpr astia::hw::reg<0x03818, astia::core::le<u32>>
            tx_descriptor_tail{};
        static constexpr astia::hw::reg<0x05400, astia::core::le<u32>> rx_address_low{};
        static constexpr astia::hw::reg<0x05404, astia::core::le<u32>> rx_address_high{};
        static constexpr astia::hw::reg<0x05410, astia::core::le<u32>> tx_address_low{};
        static constexpr astia::hw::reg<0x05414, astia::core::le<u32>> tx_address_high{};
    };

    static_assert(sizeof(e1000e_regs) == sizeof(void*),
                  "the named register map adds no storage");

    inline bool pci_match(const astia::hw::pci_device* device) {
        return device != nullptr && device->vendor_id == pci_vendor_id &&
               supported_device(device->device_id) &&
               device->class_code == pci_class_network &&
               device->subclass == pci_subclass_ethernet &&
               device->bar_count > register_bar && device->bars[register_bar].present &&
               !device->bars[register_bar].io;
    }
} // namespace astia::e1000e
