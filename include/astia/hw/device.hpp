#pragma once

#include <astia/common.hpp>
#include <astia/hw/bus.hpp>
#include <astia/hw/node.hpp>

namespace astia::hw {
    /// Receives a device's identity as bounded key=value attributes.
    ///
    /// The device formats into the sink one attribute at a time; the sink
    /// owns any storage it needs and must copy a value it keeps, because the
    /// pointers are only valid during the call.
    class device_attribute_sink {
        public:
        virtual ~device_attribute_sink() = default;

        /// Append one textual attribute.  False when the sink is full.
        virtual bool attribute(const char* key, const char* value) = 0;

        /// Append one numeric attribute as 0x-prefixed hex with `digits`
        /// digits.  False when the sink is full.
        virtual bool number(const char* key, u64 value, u8 digits) = 0;
    };

    /// A hardware device: a named topology node whose parent is normally a
    /// bus.  Drivers see this interface through the `device_info` alias.
    class device : public node {
        public:
        explicit device(const char* name = "device") : node(name) {}

        ~device() override                                 = default;
        virtual bus_kind bus() const                       = 0;
        virtual bool     equals(const device& other) const = 0;

        virtual const void* type_tag() const {
            return nullptr;
        }

        /// Publish this device's identity for userspace matching.  The
        /// default reports the bus kind and the topology path; a
        /// bus-specific device adds its ids and overrides this.
        virtual void describe(device_attribute_sink& sink) const {
            (void) sink.attribute("bus", bus_name(bus()));

            constexpr usz depth_max = 8;

            const node* chain[depth_max]{};

            usz depth = 0;

            for (const node* cursor = this; cursor != nullptr && depth < depth_max;
                 cursor             = cursor->parent()) {
                chain[depth++] = cursor;
            }

            char path[node::max_name * depth_max]{};

            usz length = 0;

            for (usz index = depth; index != 0; --index) {
                const char* name = chain[index - 1]->name();

                if (length != 0 && length + 1 < sizeof path)
                    path[length++] = '/';

                for (usz at = 0; name[at] != '\0' && length + 1 < sizeof path; ++at) {
                    path[length++] = name[at];
                }
            }

            path[length] = '\0';

            (void) sink.attribute("path", path);
        }

        static const char* bus_name(bus_kind value) {
            switch (value) {
            case bus_kind::core:
                return "core";
            case bus_kind::pci:
                return "pci";
            case bus_kind::usb:
                return "usb";
            case bus_kind::platform:
                return "platform";
            default:
                return "unknown";
            }
        }
    };

    using device_info = device;
} // namespace astia::hw
