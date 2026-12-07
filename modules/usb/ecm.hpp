#pragma once

#include "usb_protocol.hpp"

#include <stdint.h>

namespace astia::usb::ecm {
    constexpr uint8_t class_communication = 0x02;
    constexpr uint8_t subclass_ecm        = 0x06;
    constexpr uint8_t class_data          = 0x0a;

    struct interface_pair {
        const interface_model* control = nullptr;
        const interface_model* data    = nullptr;
    };

    inline bool is_control_interface(const interface_model& value) {
        return value.interface_class == class_communication &&
               value.interface_subclass == subclass_ecm;
    }

    inline bool is_data_interface(const interface_model& value) {
        return value.interface_class == class_data && value.interface_subclass == 0;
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
} // namespace astia::usb::ecm
