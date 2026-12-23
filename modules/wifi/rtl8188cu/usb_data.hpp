#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

/// USB TX/RX descriptors of the RTL8188CU data path.
///
/// Layout matches struct tx_desc_92c / rx_desc_92c of the Linux rtlwifi
/// rtl8192cu driver; every packet on the bulk endpoints starts with one.
namespace astia::rtl8188cu {
    inline constexpr usz tx_descriptor_bytes = 32;
    inline constexpr usz rx_descriptor_bytes = 24;

    /// The driver-info block after the RX descriptor is counted in units of
    /// eight bytes.
    inline constexpr usz rx_driver_info_unit = 8;

    /// USB TX queue selector (QSLT values in the vendor def.h).
    enum class tx_queue : u8 {
        best_effort = 0x00,
        background  = 0x02,
        video       = 0x05,
        voice       = 0x06,
        beacon      = 0x10,
        high        = 0x11,
        management  = 0x12,
    };

    /// Fields the driver sets on a data-path TX descriptor.  The rest stay
    /// at their reset value and the hardware fills them in.
    struct tx_options {
        tx_queue queue     = tx_queue::best_effort;
        u8       rate      = 0; ///< DESC_RATE index
        u8       mac_id    = 0;
        u8       rate_id   = 0;
        bool     broadcast = false;
        bool     use_rate  = false;
    };

    /// Writes one 32-byte descriptor for `payload_length` bytes that follow
    /// it, including the USB segment flags and the descriptor checksum.
    void build_tx_descriptor(u8* out, usz payload_length, const tx_options& options);

    /// XOR of the descriptor's sixteen 16-bit words, with the checksum field
    /// itself treated as zero.
    u16 tx_descriptor_checksum(const u8* descriptor);

    /// What the RX descriptor reports about one received frame.
    struct rx_descriptor {
        u16  length            = 0; ///< frame length the MAC reports
        usz  driver_info_bytes = 0;
        u8   shift             = 0;
        bool crc_error         = false;
        bool icv_error         = false;
        bool decrypted         = false;
        bool phy_status        = false;
        u8   rate              = 0;
        bool ht                = false;

        bool hw_error() const {
            return crc_error || icv_error;
        }
    };

    /// Decodes the 24-byte descriptor at the head of an RX buffer.
    bool parse_rx_descriptor(span<const u8> descriptor, rx_descriptor& out);

    /// The received frame inside a packet-sized RX buffer: skips the
    /// descriptor, driver info and alignment shift.  The buffer length comes
    /// from the USB transfer (a short packet ends it), so the descriptor's
    /// frame length is reported separately rather than used for trimming -
    /// the same split the vendor driver makes.
    span<const u8> rx_payload(span<const u8> buffer, const rx_descriptor& info);
} // namespace astia::rtl8188cu
