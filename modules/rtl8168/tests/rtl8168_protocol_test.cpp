#include "../rtl8168_protocol.hpp"

#include <cassert>
#include <cstdint>

using namespace astia;
using namespace astia::rtl8168;

namespace {
    constexpr u32 xid_field(u32 xid) {
        return xid << xid_shift;
    }
} // namespace

int main() {
    // XID decoding: the HID sits in TxConfig bits 20-30, masked by 0xfcf.
    assert(xid_of(xid_field(0x541)) == xid_8168h);
    assert(xid_of(xid_field(0x541) | 0x000fffffu) == xid_8168h);
    assert(xid_of(xid_field(0x4c0)) != xid_8168h);
    assert(xid_of(0) != xid_8168h);

    // RX descriptors: ownership, optional ring end and the buffer size.
    const u32 rx_first = rx_descriptor_opts1(rx_buffer_size);

    assert((rx_first & static_cast<u32>(descriptor_own)) != 0);
    assert((rx_first & static_cast<u32>(descriptor_ring_end)) == 0);
    assert(rx_length(rx_first) == rx_buffer_size);
    assert(!descriptor_completed(rx_first));

    const u32 rx_last = rx_descriptor_opts1(rx_buffer_size, true);

    assert((rx_last & static_cast<u32>(descriptor_ring_end)) != 0);

    // Completed RX descriptor: the chip clears OWN, writes the length and
    // raises error bits as needed.
    const u32 rx_done = 0x000001a0u; // 416 bytes, no error

    assert(descriptor_completed(rx_done));
    assert(rx_length(rx_done) == 416);
    assert(!rx_failed(rx_done));
    assert(rx_failed(rx_done | static_cast<u32>(rx_error_crc)));
    assert(rx_failed(rx_done | static_cast<u32>(rx_error_runt)));
    assert(rx_failed(rx_done | static_cast<u32>(rx_error_resource)));
    assert(rx_failed(rx_done | static_cast<u32>(rx_error_watchdog)));

    // TX descriptors: first and last fragment are always set for the single
    // descriptor frames this driver sends.
    const u32 tx = tx_descriptor_opts1(1514);

    assert((tx & static_cast<u32>(descriptor_own)) != 0);
    assert((tx & static_cast<u32>(descriptor_first_fragment)) != 0);
    assert((tx & static_cast<u32>(descriptor_last_fragment)) != 0);
    assert((tx & 0xffffu) == 1514);
    assert(!descriptor_completed(tx));
    assert(descriptor_completed(tx & ~static_cast<u32>(descriptor_own)));

    const u32 tx_last = tx_descriptor_opts1(1514, true);

    assert((tx_last & static_cast<u32>(descriptor_ring_end)) != 0);

    // PHY OCP encoding: address is 0xa400 + 2 * MII register.
    assert(phy_ocp_address(0) == 0xa400);
    assert(phy_ocp_address(1) == 0xa402);
    assert(phy_ocp_address(31) == 0xa43e);

    const u32 write = phy_ocp_write_value(0, 0x1140);

    assert((write & phy_ocp_write_flag) != 0);
    assert(write == (phy_ocp_write_flag | (0xa400u << 15) | 0x1140u));
    assert((write & 0xffffu) == 0x1140);

    const u32 read = phy_ocp_read_value(1);

    assert((read & phy_ocp_write_flag) == 0);
    assert((read & phy_ocp_read_flag) != 0);
    assert(read == (phy_ocp_read_flag | (0xa402u << 15)));

    // Interrupt aggregation includes the link change and both directions.
    assert((interrupt_rx_tx & interrupt_link_change) != 0);
    assert((interrupt_rx_tx & interrupt_rx_ok) != 0);
    assert((interrupt_rx_tx & interrupt_tx_ok) != 0);

    // Descriptor layout: opts1/opts2 then the 64-bit buffer address.
    static_assert(sizeof(tx_descriptor) == 16);
    static_assert(sizeof(rx_descriptor) == 16);

    tx_descriptor txd{};

    txd.opts1       = tx_descriptor_opts1(1514);
    txd.address_low = 0x12345678;

    assert(txd.opts1 == tx);

    // PCI matching: the video card does not match, the NIC does.
    astia::hw::pci_device nic{};

    nic.vendor_id                  = pci_vendor_id;
    nic.device_id                  = pci_device_id;
    nic.class_code                 = pci_class_network;
    nic.subclass                   = pci_subclass_ethernet;
    nic.programming_interface      = pci_programming_interface;
    nic.bar_count                  = 6;
    nic.bars[register_bar].present = true;

    assert(pci_match(&nic));
    assert(!pci_match(nullptr));

    astia::hw::pci_device other = nic;

    other.device_id = 0x8139;

    assert(!pci_match(&other));

    other                            = nic;
    other.bars[register_bar].present = false;

    assert(!pci_match(&other));

    other                       = nic;
    other.bars[register_bar].io = true;

    assert(!pci_match(&other));

    return 0;
}
