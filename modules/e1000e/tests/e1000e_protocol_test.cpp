#include "../e1000e_protocol.hpp"

#include <cassert>
#include <cstdint>

using namespace astia;
using namespace astia::e1000e;

int main() {
    // PCI identity: the e1000e family shares the Intel vendor id.
    astia::hw::pci_device device{};

    device.vendor_id                  = pci_vendor_id;
    device.device_id                  = pci_device_82574l;
    device.class_code                 = pci_class_network;
    device.subclass                   = pci_subclass_ethernet;
    device.bar_count                  = 6;
    device.bars[register_bar].present = true;

    assert(pci_match(&device));
    assert(!pci_match(nullptr));

    astia::hw::pci_device other = device;

    other.vendor_id = 0x10ec;

    assert(!pci_match(&other));

    other           = device;
    other.device_id = 0x8139;

    assert(!pci_match(&other));

    other                            = device;
    other.bars[register_bar].present = false;

    assert(!pci_match(&other));

    other                       = device;
    other.bars[register_bar].io = true;

    assert(!pci_match(&other));

    // I219 variants are part of the same family.
    assert(supported_device(pci_device_i219_lm));
    assert(supported_device(pci_device_i219_v));
    assert(!supported_device(0x100e));

    // TX command: EOP + IFCS + RS and the frame length.
    const u32 command = tx_descriptor_command(1518);

    assert((command & tx_cmd_end_of_packet) != 0);
    assert((command & tx_cmd_insert_fcs) != 0);
    assert((command & tx_cmd_report_status) != 0);
    assert(tx_descriptor_length(command) == 1518);
    assert(tx_descriptor_length(tx_descriptor_command(0x12345)) == 0x2345);

    assert(tx_descriptor_completed(tx_status_descriptor_done));
    assert(!tx_descriptor_completed(0));

    // RX status decoding.
    assert(rx_descriptor_completed(rx_status_descriptor_done));
    assert(!rx_descriptor_completed(0));
    assert(!rx_descriptor_failed(0));
    assert(rx_descriptor_failed(rx_error_seq));
    assert(rx_descriptor_failed(rx_error_ce));
    assert(rx_descriptor_failed(rx_error_rxe));

    // MDIC encoding: opcode, PHY address, register and data.
    const u32 read = mdic_read_value(mii_bmsr);

    assert((read & mdic_op_read) != 0);
    assert(((read >> mdic_reg_shift) & mdic_reg_mask) == mii_bmsr);
    assert((read & mdic_data_mask) == 0);

    const u32 write = mdic_write_value(mii_bmcr, 0x1140);

    assert((write & mdic_op_write) != 0);
    assert(((write >> mdic_reg_shift) & mdic_reg_mask) == mii_bmcr);
    assert((write & mdic_data_mask) == 0x1140);

    // Descriptor layout: 16 bytes, buffer address first.
    static_assert(sizeof(rx_descriptor) == 16);
    static_assert(sizeof(tx_descriptor) == 16);

    tx_descriptor txd{};

    txd.buffer_low = 0x12345678;
    txd.length     = 60;
    // The descriptor stores the top byte of the lower dword.
    txd.command = static_cast<u8>(
        (tx_cmd_end_of_packet | tx_cmd_insert_fcs | tx_cmd_report_status) >> 24);

    assert(txd.length == 60);
    assert(txd.command == 0x0b);

    rx_descriptor rxd{};

    rxd.status = rx_status_descriptor_done | rx_status_end_of_packet;

    assert(rx_descriptor_completed(rxd.status));

    return 0;
}
