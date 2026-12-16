#include "wifi.hpp"

namespace astia::wifi {
    namespace {
        device* devices[device_max]{};
        usz     device_count_value = 0;
    } // namespace

    bool register_device(device& value) {
        for (usz index = 0; index < device_count_value; ++index) {
            if (devices[index] == &value)
                return true;
        }

        if (device_count_value == device_max)
            return false;

        devices[device_count_value++] = &value;

        return true;
    }

    void unregister_device(device& value) {
        for (usz index = 0; index < device_count_value; ++index) {
            if (devices[index] != &value)
                continue;

            devices[index]                  = devices[device_count_value - 1];
            devices[device_count_value - 1] = nullptr;

            --device_count_value;

            return;
        }
    }

    usz device_count() {
        return device_count_value;
    }

    device* device_at(usz index) {
        return index < device_count_value ? devices[index] : nullptr;
    }
} // namespace astia::wifi
