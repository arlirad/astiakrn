#pragma once

#include "usb_protocol.hpp"

#include <stdint.h>

namespace astia::usb::ncm {
    constexpr uint8_t class_communication = 0x02;
    constexpr uint8_t subclass_ncm        = 0x0d;
    constexpr uint8_t class_data          = 0x0a;

    constexpr uint8_t request_set_packet_filter  = 0x43;
    constexpr uint8_t request_get_ntb_parameters = 0x80;
    constexpr uint8_t request_set_crc_mode       = 0x8a;
    constexpr uint8_t request_get_net_address    = 0x81;
    constexpr uint8_t request_set_ntb_format     = 0x84;
    constexpr uint8_t request_set_ntb_input_size = 0x86;

    constexpr uint16_t packet_filter_directed      = 1u << 0;
    constexpr uint16_t packet_filter_multicast     = 1u << 1;
    constexpr uint16_t packet_filter_all_multicast = 1u << 2;
    constexpr uint16_t packet_filter_broadcast     = 1u << 3;

    constexpr uint16_t ntb16_supported = 1u << 0;
    constexpr uint16_t ntb32_supported = 1u << 1;

    constexpr uint32_t nth16_signature     = 0x484d434e;
    constexpr uint32_t ndp16_signature     = 0x304d434e;
    constexpr uint32_t ndp16_signature_alt = 0x314d434e;

    struct interface_pair {
        const interface_model* control = nullptr;
        const interface_model* data    = nullptr;
    };

    inline bool is_control_interface(const interface_model& value) {
        return value.interface_class == class_communication &&
               value.interface_subclass == subclass_ncm;
    }

    inline bool is_data_interface(const interface_model& value) {
        // NCM data interfaces carry the NTB protocol (0x01); some devices
        // still advertise the generic 0x00 protocol.
        return value.interface_class == class_data && value.interface_subclass == 0 &&
               (value.interface_protocol == 0 || value.interface_protocol == 1);
    }

    inline const endpoint_model* bulk_in_endpoint(const interface_model& value) {
        for (unsigned index = 0; index < value.endpoint_count; ++index) {
            const endpoint_model& endpoint = value.endpoints[index];

            if (endpoint.in && endpoint.type == transfer_type::bulk)
                return &endpoint;
        }

        return nullptr;
    }

    inline const endpoint_model* bulk_out_endpoint(const interface_model& value) {
        for (unsigned index = 0; index < value.endpoint_count; ++index) {
            const endpoint_model& endpoint = value.endpoints[index];

            if (!endpoint.in && endpoint.type == transfer_type::bulk)
                return &endpoint;
        }

        return nullptr;
    }

    inline bool find_interface_pair(const configuration_model& configuration,
                                    interface_pair&            pair) {
        pair = {};

        const unsigned count = configuration.interface_descriptors != 0
                                   ? configuration.interface_descriptors
                                   : configuration.interface_count;

        for (unsigned index = 0; index < count; ++index) {
            const interface_model& value = configuration.interfaces[index];

            if (pair.control == nullptr && is_control_interface(value)) {
                pair.control = &value;
                continue;
            }

            if (!is_data_interface(value))
                continue;

            const bool has_in  = bulk_in_endpoint(value) != nullptr;
            const bool has_out = bulk_out_endpoint(value) != nullptr;

            if (pair.data == nullptr || (has_in && has_out))
                pair.data = &value;
        }

        return pair.control != nullptr && pair.data != nullptr &&
               bulk_in_endpoint(*pair.data) != nullptr &&
               bulk_out_endpoint(*pair.data) != nullptr;
    }

    inline uint16_t le16(const uint8_t* data) {
        return static_cast<uint16_t>(data[0]) |
               static_cast<uint16_t>(static_cast<uint16_t>(data[1]) << 8);
    }

    inline uint32_t le32(const uint8_t* data) {
        return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
               (static_cast<uint32_t>(data[2]) << 16) |
               (static_cast<uint32_t>(data[3]) << 24);
    }

    inline void store_le16(uint8_t* data, uint16_t value) {
        data[0] = static_cast<uint8_t>(value);
        data[1] = static_cast<uint8_t>(value >> 8);
    }

    inline void store_le32(uint8_t* data, uint32_t value) {
        data[0] = static_cast<uint8_t>(value);
        data[1] = static_cast<uint8_t>(value >> 8);
        data[2] = static_cast<uint8_t>(value >> 16);
        data[3] = static_cast<uint8_t>(value >> 24);
    }

    inline bool parse_parameters(const uint8_t* data, uint32_t length, uint32_t& in_max,
                                 uint32_t& out_max, uint16_t* out_divisor = nullptr,
                                 uint16_t* out_remainder = nullptr,
                                 uint16_t* out_alignment = nullptr,
                                 uint16_t* out_datagrams = nullptr) {
        if (data == nullptr || length < 28 || le16(data) < 28 ||
            (le16(data + 2) & 1u) == 0)
            return false;

        in_max  = le32(data + 4);
        out_max = le32(data + 16);

        if (out_divisor != nullptr)
            *out_divisor = le16(data + 20);
        if (out_remainder != nullptr)
            *out_remainder = le16(data + 22);
        if (out_alignment != nullptr)
            *out_alignment = le16(data + 24);
        if (out_datagrams != nullptr)
            *out_datagrams = le16(data + 26);

        return in_max >= 2048 && out_max >= 2048;
    }

    inline uint16_t ntb_formats(const uint8_t* data) {
        return data == nullptr ? 0 : le16(data + 2);
    }

    inline void make_ntb_input_size(uint8_t* data, uint32_t size) {
        store_le32(data, size);
    }

    constexpr uint32_t align_up(uint32_t value, uint32_t alignment) {
        if (alignment <= 1)
            return value;

        return ((value + alignment - 1) / alignment) * alignment;
    }

    inline uint32_t ncm_modulus(uint16_t value, uint32_t fallback) {
        if (value < 4 || value >= 0x8000u || (value & (value - 1)) != 0)
            return fallback;

        return value;
    }

    inline bool make_ntb16(uint8_t* data, uint32_t capacity, const uint8_t* frame,
                           uint32_t frame_length, uint32_t& total_length,
                           uint16_t sequence = 0, uint16_t output_divisor = 4,
                           uint16_t output_remainder = 0,
                           uint16_t output_alignment = 4,
                           uint16_t output_datagrams = 40) {
        constexpr uint32_t nth_length = 12;
        constexpr uint32_t ndp_length = 16;

        const uint32_t modulus =
            ncm_modulus(output_divisor == 0 ? 4 : output_divisor, 4);
        const uint32_t alignment =
            ncm_modulus(output_alignment == 0 ? 4 : output_alignment, 4);
        const uint32_t ndp_offset = align_up(nth_length, alignment);

        // The device's remainder applies to the payload after the Ethernet
        // header; Linux cdc_ncm adjusts it with ETH_HLEN before aligning.
        const uint32_t remainder =
            output_remainder < modulus
                ? (static_cast<uint32_t>(output_remainder) + modulus -
                   (14 % modulus)) %
                      modulus
                : (modulus - (14 % modulus)) % modulus;
        // Linux cdc_ncm reserves the full NDP area derived from
        // wNtbOutMaxDatagrams and places the first datagram after it.  Some
        // gadget parsers expect that layout even though the DPE index is
        // authoritative.
        uint32_t datagrams = output_datagrams == 0 ? 40 : output_datagrams;
        if (datagrams > 64)
            datagrams = 64;

        const uint32_t ndp_area = 8 + (datagrams + 1) * 4;
        const uint32_t frame_offset =
            align_up(ndp_offset + ndp_area, modulus) + remainder;

        if (data == nullptr || frame == nullptr || capacity < frame_offset ||
            frame_length < 14 || frame_length > capacity - frame_offset)
            return false;

        for (uint32_t index = 0; index < frame_offset; ++index)
            data[index] = 0;

        store_le32(data + 0, nth16_signature);
        store_le16(data + 4, nth_length);
        store_le16(data + 6, sequence);
        store_le16(data + 8, static_cast<uint16_t>(frame_offset + frame_length));
        store_le16(data + 10, static_cast<uint16_t>(ndp_offset));

        store_le32(data + ndp_offset, ndp16_signature);
        store_le16(data + ndp_offset + 4, ndp_length);
        store_le16(data + ndp_offset + 6, 0);
        store_le16(data + ndp_offset + 8, static_cast<uint16_t>(frame_offset));
        store_le16(data + ndp_offset + 10, static_cast<uint16_t>(frame_length));

        for (uint32_t index = 0; index < frame_length; ++index)
            data[frame_offset + index] = frame[index];

        total_length = frame_offset + frame_length;
        return true;
    }

    inline bool packet_view(const uint8_t* data, uint32_t length, uint32_t& offset,
                            uint32_t& frame_length) {
        if (data == nullptr || length < 28 || le32(data) != nth16_signature ||
            le16(data + 4) != 12)
            return false;

        const uint32_t block_length = le16(data + 8);
        const uint32_t ndp_offset   = le16(data + 10);

        if (block_length < 28 || block_length > length || ndp_offset < 12 ||
            ndp_offset > block_length - 16 || (ndp_offset & 3u) != 0)
            return false;

        if (le32(data + ndp_offset) != ndp16_signature &&
            le32(data + ndp_offset) != ndp16_signature_alt)
            return false;

        const uint32_t ndp_length = le16(data + ndp_offset + 4);
        if (ndp_length < 16 || (ndp_length & 3u) != 0 ||
            ndp_length > block_length - ndp_offset)
            return false;

        const uint32_t frame_offset = le16(data + ndp_offset + 8);
        const uint32_t size         = le16(data + ndp_offset + 10);

        if (frame_offset < 12 || size < 14 || frame_offset > block_length ||
            size > block_length - frame_offset)
            return false;

        offset       = frame_offset;
        frame_length = size;
        return true;
    }
} // namespace astia::usb::ncm
