#pragma once

#include <astia/mm/shptr.hpp>
#include <astia/net/netdev.hpp>

namespace astia::net {
    class registry final {
        public:
        static constexpr u32 max_devices = 32;

        bool register_device(netdev& device) {
            for (u32 i = 0; i < _count; ++i) {
                if (_devices[i].get() == &device)
                    return true;

                if (same_name(*_devices[i], device.name()))
                    return false;
            }

            if (!device.valid() || _count == max_devices)
                return false;

            _devices[_count++] = mm::shptr<netdev>::borrowed(&device);

            return true;
        }

        bool unregister_device(netdev& device) {
            for (u32 i = 0; i < _count; ++i) {
                if (_devices[i].get() != &device)
                    continue;

                _devices[i]      = _devices[--_count];
                _devices[_count] = {};

                return true;
            }

            return false;
        }

        netdev* at(u32 index) const {
            return index < _count ? _devices[index].get() : nullptr;
        }

        u32 count() const {
            return _count;
        }

        /// One-based interface index used on the wire, 0 when absent.
        u32 index_of(const netdev& device) const {
            for (u32 i = 0; i < _count; ++i) {
                if (_devices[i].get() == &device)
                    return i + 1;
            }

            return 0;
        }

        private:
        static bool same_name(const netdev& device, const char* name) {
            if (name == nullptr)
                return false;

            for (u32 index = 0; index < 16; ++index) {
                if (device.name()[index] != name[index])
                    return false;

                if (name[index] == '\0')
                    return true;
            }

            return false;
        }

        mm::shptr<netdev> _devices[max_devices]{};
        u32               _count = 0;
    };

    registry& devices();
} // namespace astia::net
