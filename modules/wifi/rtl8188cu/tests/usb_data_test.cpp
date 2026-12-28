#include "usb_data.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::rtl8188cu::build_tx_descriptor;
    using astia::rtl8188cu::parse_rx_descriptor;
    using astia::rtl8188cu::rx_descriptor;
    using astia::rtl8188cu::rx_descriptor_bytes;
    using astia::rtl8188cu::rx_payload;
    using astia::rtl8188cu::tx_descriptor_bytes;
    using astia::rtl8188cu::tx_options;
    using astia::rtl8188cu::tx_queue;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    u32 get_le32(const u8* at) {
        return static_cast<u32>(at[0]) | (static_cast<u32>(at[1]) << 8) |
               (static_cast<u32>(at[2]) << 16) | (static_cast<u32>(at[3]) << 24);
    }

    u16 get_le16(const u8* at) {
        return static_cast<u16>(static_cast<u16>(at[0]) |
                                static_cast<u16>(static_cast<u16>(at[1]) << 8));
    }

    void put_le32(u8* at, u32 value) {
        at[0] = static_cast<u8>(value);
        at[1] = static_cast<u8>(value >> 8);
        at[2] = static_cast<u8>(value >> 16);
        at[3] = static_cast<u8>(value >> 24);
    }
} // namespace

int main() {
    // TX: field placement matches struct tx_desc_92c.
    {
        u8 descriptor[tx_descriptor_bytes]{};

        tx_options options;

        options.queue     = tx_queue::management;
        options.rate      = 0x1b;
        options.mac_id    = 2;
        options.rate_id   = 5;
        options.broadcast = true;
        options.use_rate  = true;

        build_tx_descriptor(descriptor, 100, options);

        check(get_le32(descriptor + 0) == 0x8d200064u, "tx dword0");
        check(get_le32(descriptor + 4) == 0x00051202u, "tx dword1");
        check(get_le32(descriptor + 16) == 0x00000100u, "tx dword4");
        check(get_le32(descriptor + 20) == 0x0001ff1bu, "tx dword5");

        // The stored checksum makes the XOR of all sixteen words zero.
        u16 total = 0;

        for (unsigned word = 0; word < 16; ++word) {
            total ^= get_le16(descriptor + word * 2);
        }

        check(total == 0, "tx checksum balances");

        options.queue = tx_queue::voice;

        build_tx_descriptor(descriptor, 100, options);
        check(get_le32(descriptor + 4) == 0x00050702u, "tx voice queue");
    }

    // TX: payload length saturates the 16-bit field.
    {
        u8 descriptor[tx_descriptor_bytes]{};

        build_tx_descriptor(descriptor, 0x12345, tx_options{});

        check((get_le32(descriptor) & 0xffffu) == 0x2345u, "tx length masked");
    }

    // TX: the checksum is word 14; word 15 remains part of the XOR.
    {
        u8 descriptor[tx_descriptor_bytes]{};

        descriptor[28] = 0x34;
        descriptor[29] = 0x12;
        descriptor[30] = 0x78;
        descriptor[31] = 0x56;

        check(astia::rtl8188cu::tx_descriptor_checksum(descriptor) == 0x5678u,
              "tx checksum field word");
    }

    // RX: fields decode and the payload skips descriptor, driver info and
    // shift.
    {
        u8 buffer[rx_descriptor_bytes + 16 + 2 + 12]{};

        const u32 dword0 = 10u | (1u << 14) | // length, crc error
                           (2u << 16) |       // driver info units
                           (2u << 24) |       // shift
                           (1u << 26) |       // phy status
                           (1u << 27);        // software decrypt

        put_le32(buffer + 0, dword0);
        put_le32(buffer + 12, 0x4bu); // rate 0x0b, ht

        for (unsigned index = 0; index < 12; ++index) {
            buffer[rx_descriptor_bytes + 18 + index] = static_cast<u8>('a' + index);
        }

        rx_descriptor info;

        check(parse_rx_descriptor(span<const u8>(buffer, sizeof buffer), info),
              "rx parsed");
        check(info.length == 10, "rx length");
        check(info.crc_error, "rx crc error");
        check(!info.icv_error, "rx icv ok");
        check(info.driver_info_bytes == 16, "rx driver info bytes");
        check(info.shift == 2, "rx shift");
        check(info.phy_status, "rx phy status");
        check(!info.decrypted, "rx software decrypt");
        check(info.hw_error(), "rx hw error");
        check(info.rate == 0x0b, "rx rate");
        check(info.ht, "rx ht");

        const span<const u8> payload =
            rx_payload(span<const u8>(buffer, sizeof buffer), info);

        check(payload.size() == 10, "rx payload size");
        check(payload.data()[0] == 'a' && payload.data()[9] == 'j', "rx payload bytes");
    }

    // RX: a clean frame is decrypted and error free.
    {
        u8 buffer[rx_descriptor_bytes]{};

        put_le32(buffer + 0, 60u);

        rx_descriptor info;

        check(parse_rx_descriptor(span<const u8>(buffer, sizeof buffer), info),
              "rx clean parsed");
        check(info.decrypted, "rx hardware decrypt");
        check(!info.hw_error(), "rx clean no error");
        check(rx_payload(span<const u8>(buffer, sizeof buffer), info).size() == 0,
              "rx empty payload");
    }

    // RX: a truncated descriptor is refused.
    {
        u8 buffer[rx_descriptor_bytes - 1]{};

        rx_descriptor info;

        check(!parse_rx_descriptor(span<const u8>(buffer, sizeof buffer), info),
              "short rx descriptor refused");
    }

    if (failures != 0) {
        std::printf("%d usb data test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS usb_data_unit\n");

    return 0;
}
