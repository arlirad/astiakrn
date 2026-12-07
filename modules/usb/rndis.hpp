#pragma once

#include "usb_protocol.hpp"

#include <stdint.h>

namespace astia::usb::rndis {
    constexpr uint8_t class_wireless_controller = 0xe0;
    constexpr uint8_t subclass_rndis            = 0x01;
    constexpr uint8_t protocol_rndis            = 0x03;
    constexpr uint8_t class_communication       = 0x02;
    constexpr uint8_t subclass_acm              = 0x02;
    constexpr uint8_t protocol_vendor           = 0xff;
    constexpr uint8_t class_data                = 0x0a;

    constexpr uint32_t message_packet          = 0x00000001;
    constexpr uint32_t message_initialize      = 0x00000002;
    constexpr uint32_t message_halt            = 0x00000003;
    constexpr uint32_t message_query           = 0x00000004;
    constexpr uint32_t message_set             = 0x00000005;
    constexpr uint32_t message_keepalive       = 0x00000008;
    constexpr uint32_t message_initialize_done = 0x80000002;
    constexpr uint32_t message_query_done      = 0x80000004;
    constexpr uint32_t message_set_done        = 0x80000005;
    constexpr uint32_t message_keepalive_done  = 0x80000008;

    constexpr uint32_t status_success       = 0x00000000;
    constexpr uint32_t status_not_supported = 0xc00000bb;

    constexpr uint32_t medium_802_3                = 0;
    constexpr uint32_t packet_filter_directed      = 1u << 0;
    constexpr uint32_t packet_filter_multicast     = 1u << 1;
    constexpr uint32_t packet_filter_all_multicast = 1u << 2;
    constexpr uint32_t packet_filter_broadcast     = 1u << 3;

    constexpr uint32_t oid_gen_current_packet_filter = 0x0001010e;
    constexpr uint32_t oid_802_3_permanent_address   = 0x01010101;
    constexpr uint32_t oid_802_3_current_address     = 0x01010102;

    constexpr uint8_t request_send_encapsulated = 0x00;
    constexpr uint8_t request_get_encapsulated  = 0x01;

    struct interface_pair {
        const interface_model* control = nullptr;
        const interface_model* data    = nullptr;
    };

    inline bool is_control_interface(const interface_model& value) {
        if (value.interface_class == class_wireless_controller &&
            value.interface_subclass == subclass_rndis &&
            value.interface_protocol == protocol_rndis)
            return true;

        // Microsoft RNDIS also appears as a CDC ACM/vendor interface.
        return value.interface_class == class_communication &&
               value.interface_subclass == subclass_acm &&
               value.interface_protocol == protocol_vendor;
    }

    inline bool is_data_interface(const interface_model& value) {
        return value.interface_class == class_data && value.interface_subclass == 0 &&
               value.interface_protocol == 0;
    }

    inline bool find_interface_pair(const configuration_model& configuration,
                                    interface_pair&            pair) {
        pair = {};

        const unsigned interface_count = configuration.interface_descriptors != 0
                                             ? configuration.interface_descriptors
                                             : configuration.interface_count;

        for (unsigned index = 0; index < interface_count; ++index) {
            const interface_model& value = configuration.interfaces[index];

            if (pair.control == nullptr && is_control_interface(value)) {
                pair.control = &value;
            }
            else if (is_data_interface(value)) {
                bool has_bulk_in  = false;
                bool has_bulk_out = false;

                for (unsigned endpoint_index = 0; endpoint_index < value.endpoint_count;
                     ++endpoint_index) {
                    const endpoint_model& endpoint = value.endpoints[endpoint_index];

                    has_bulk_in = has_bulk_in ||
                                  (endpoint.in && endpoint.type == transfer_type::bulk);
                    has_bulk_out = has_bulk_out ||
                                   (!endpoint.in && endpoint.type == transfer_type::bulk);
                }

                if (pair.data == nullptr || (has_bulk_in && has_bulk_out))
                    pair.data = &value;
            }
        }

        return pair.control != nullptr && pair.data != nullptr;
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

    inline bool valid_pair(const interface_pair& pair) {
        return pair.control != nullptr && pair.data != nullptr &&
               bulk_in_endpoint(*pair.data) != nullptr &&
               bulk_out_endpoint(*pair.data) != nullptr;
    }

    inline uint32_t le32(const uint8_t* data) {
        return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
               (static_cast<uint32_t>(data[2]) << 16) |
               (static_cast<uint32_t>(data[3]) << 24);
    }

    inline void store_le32(uint8_t* data, uint32_t value) {
        data[0] = static_cast<uint8_t>(value);
        data[1] = static_cast<uint8_t>(value >> 8);
        data[2] = static_cast<uint8_t>(value >> 16);
        data[3] = static_cast<uint8_t>(value >> 24);
    }

    inline void make_initialize(uint8_t* message, uint32_t request_id,
                                uint32_t max_transfer = 0x4000) {
        for (unsigned index = 0; index < 24; ++index) {
            message[index] = 0;
        }

        store_le32(message + 0, message_initialize);
        store_le32(message + 4, 24);
        store_le32(message + 8, request_id);
        store_le32(message + 12, 1);
        store_le32(message + 16, 0);
        store_le32(message + 20, max_transfer);
    }

    inline void make_query(uint8_t* message, uint32_t request_id, uint32_t oid) {
        for (unsigned index = 0; index < 28; ++index) {
            message[index] = 0;
        }

        store_le32(message + 0, message_query);
        store_le32(message + 4, 28);
        store_le32(message + 8, request_id);
        store_le32(message + 12, oid);
    }

    inline void make_set_filter(uint8_t* message, uint32_t request_id, uint32_t filter) {
        for (unsigned index = 0; index < 32; ++index) {
            message[index] = 0;
        }

        store_le32(message + 0, message_set);
        store_le32(message + 4, 32);
        store_le32(message + 8, request_id);
        store_le32(message + 12, oid_gen_current_packet_filter);
        store_le32(message + 16, 4);
        store_le32(message + 20, 16);
        store_le32(message + 28, filter);
    }

    inline bool initialize_complete(const uint8_t* message, uint32_t length,
                                    uint32_t request_id) {
        return message != nullptr && length >= 52 &&
               le32(message) == message_initialize_done && le32(message + 4) >= 52 &&
               le32(message + 8) == request_id && le32(message + 12) == status_success &&
               le32(message + 16) == 1 && le32(message + 20) == 0 &&
               le32(message + 24) == 1 && le32(message + 28) == medium_802_3 &&
               le32(message + 32) != 0 && le32(message + 36) != 0;
    }

    inline bool query_complete(const uint8_t* message, uint32_t length,
                               uint32_t request_id, uint8_t* value, uint32_t capacity,
                               uint32_t& value_length) {
        value_length = 0;

        if (message == nullptr || length < 24 || le32(message) != message_query_done ||
            le32(message + 8) != request_id || le32(message + 12) != status_success)
            return false;

        const uint32_t data_length    = le32(message + 16);
        const uint32_t data_offset    = le32(message + 20);
        const uint32_t start          = 8 + data_offset;
        const uint32_t message_length = le32(message + 4);

        if (start > message_length || data_length > message_length - start ||
            start > length || data_length > length - start || data_length > capacity)
            return false;

        for (uint32_t index = 0; index < data_length; ++index) {
            value[index] = message[start + index];
        }

        value_length = data_length;

        return true;
    }

    inline bool set_complete(const uint8_t* message, uint32_t length,
                             uint32_t request_id) {
        return message != nullptr && length >= 16 && le32(message) == message_set_done &&
               le32(message + 4) >= 16 && le32(message + 8) == request_id &&
               le32(message + 12) == status_success;
    }

    inline bool make_packet(uint8_t* message, uint32_t capacity, const uint8_t* frame,
                            uint32_t frame_length, uint32_t& message_length) {
        constexpr uint32_t header_length = 44;

        if (message == nullptr || frame == nullptr || frame_length == 0 ||
            capacity < header_length || frame_length > capacity - header_length)
            return false;

        for (uint32_t index = 0; index < header_length; ++index) {
            message[index] = 0;
        }

        store_le32(message + 0, message_packet);
        store_le32(message + 4, header_length + frame_length);
        store_le32(message + 8, 36);
        store_le32(message + 12, frame_length);

        for (uint32_t index = 0; index < frame_length; ++index) {
            message[header_length + index] = frame[index];
        }

        message_length = header_length + frame_length;

        return true;
    }

    inline bool packet_view(const uint8_t* message, uint32_t length,
                            uint32_t& data_offset, uint32_t& data_length) {
        if (message == nullptr || length < 44 || le32(message) != message_packet)
            return false;

        const uint32_t message_length = le32(message + 4);
        const uint32_t offset         = le32(message + 8);
        const uint32_t packet_length  = le32(message + 12);
        const uint32_t start          = 8 + offset;

        if (message_length < 44 || message_length > length || start > message_length ||
            packet_length > message_length - start)
            return false;

        data_offset = start;
        data_length = packet_length;

        return packet_length != 0;
    }
} // namespace astia::usb::rndis
