#include <astia/api/errno.h>
#include <astia/api/netlink.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/hw/device.hpp>
#include <astia/hw/device_event.hpp>
#include <astia/init.hpp>
#include <astia/net/netlink.hpp>

// Bridge between the hardware device registry and the netlink event stream.
//
// The device registry knows nothing about netlink: it publishes facts through
// hw::device_event listeners.  This file is the net side of that contract -
// it serializes an event, records it for coldplug and broadcasts it on the
// devd group.

namespace astia::net {
    namespace {
        /// Coldplug depth and size of one serialized row.  A device that does
        /// not fit is still reported on the live stream; the snapshot simply
        /// omits it.
        constexpr usz record_capacity = 32;
        constexpr usz record_bytes    = 192;

        struct device_record {
            bool                  used = false;
            astia_nl_device_event header{};
            u8                    attributes[record_bytes]{};
        };

        // The dump path reads the records while it holds the socket lock, and
        // the event listener writes them from bind context.  The lock is only
        // held around the copy: the listener drops it before broadcasting, so
        // there is no socket-lock inversion.
        core::spinlock records_lock;
        device_record  records[record_capacity]{};

        /// Formats device attributes into a bounded buffer as
        /// NUL-terminated "key=value" strings.
        class attribute_writer final : public hw::device_attribute_sink {
            public:
            explicit attribute_writer(span<u8> output) : _output(output) {}

            bool attribute(const char* key, const char* value) override {
                const usz mark = _length;

                if (append(key) && append("=") && append(value) && append_byte(0))
                    return true;

                _length = mark;

                return false;
            }

            bool number(const char* key, u64 value, u8 digits) override {
                char text[20]{};

                usz at = 0;

                text[at++] = '0';
                text[at++] = 'x';

                for (u8 index = digits; index != 0; --index) {
                    const u8 nibble = static_cast<u8>((value >> ((index - 1) * 4)) & 0xf);

                    text[at++] = nibble < 10 ? static_cast<char>('0' + nibble)
                                             : static_cast<char>('a' + nibble - 10);
                }

                text[at] = '\0';

                return attribute(key, text);
            }

            usz length() const {
                return _length;
            }

            private:
            bool append(const char* text) {
                for (usz index = 0; text[index] != '\0'; ++index) {
                    if (!append_byte(static_cast<u8>(text[index])))
                        return false;
                }

                return true;
            }

            bool append_byte(u8 value) {
                if (_length == _output.size())
                    return false;

                _output[_length++] = value;

                return true;
            }

            span<u8> _output;
            usz      _length = 0;
        };

        struct device_message {
            astia_nl_device_event header{};
            u8                    attributes[record_bytes]{};
        };

        usz message_length(const device_message& value) {
            return sizeof value.header + value.header.attributes_length;
        }

        device_message make_message(const hw::device_event& value) {
            device_message message{};

            message.header.kind = ASTIA_NL_DEVICE_AVAILABLE;

            attribute_writer writer(
                span<u8>(message.attributes, sizeof message.attributes));

            value.target->describe(writer);

            message.header.attributes_length = static_cast<u32>(writer.length());

            return message;
        }

        void record_message(const device_message& message) {
            arch::interrupt_spinlock_guard guard(records_lock);

            for (const device_record& record : records) {
                if (!record.used ||
                    record.header.attributes_length != message.header.attributes_length)
                    continue;

                bool same = true;

                for (u32 index = 0; index < message.header.attributes_length; ++index) {
                    if (record.attributes[index] != message.attributes[index]) {
                        same = false;

                        break;
                    }
                }

                if (same)
                    return;
            }

            for (device_record& record : records) {
                if (record.used)
                    continue;

                record.used   = true;
                record.header = message.header;

                for (u32 index = 0; index < message.header.attributes_length; ++index) {
                    record.attributes[index] = message.attributes[index];
                }

                return;
            }
        }

        void device_available(const hw::device_event& value) {
            if (value.target == nullptr || value.kind != hw::device_event_kind::available)
                return;

            const device_message message = make_message(value);

            record_message(message);

            (void) broadcast_netlink_event(ASTIA_NL_DEVD_EVENT, &message);
        }

        struct device_event_handler : handler<device_event_handler, ASTIA_NL_DEVD_EVENT,
                                              message_kind::event, ASTIA_NL_DEVD_GROUP> {
            static usz event(const void* value, span<u8> payload) {
                const auto& message = *static_cast<const device_message*>(value);

                const usz total = message_length(message);

                if (payload.size() < total)
                    return 0;

                __builtin_memcpy(payload.data(), &message.header, sizeof message.header);

                for (u32 index = 0; index < message.header.attributes_length; ++index) {
                    payload[sizeof message.header + index] = message.attributes[index];
                }

                return total;
            }
        };

        struct device_list_handler
            : handler<device_list_handler, ASTIA_NL_DEVD_GET_DEVICES,
                      message_kind::dump> {
            static i32 fill(usz index, span<u8> payload) {
                arch::interrupt_spinlock_guard guard(records_lock);

                usz seen = 0;

                for (const device_record& record : records) {
                    if (!record.used)
                        continue;

                    if (seen++ != index)
                        continue;

                    const usz total =
                        sizeof record.header + record.header.attributes_length;

                    if (payload.size() < total)
                        return 0;

                    __builtin_memcpy(payload.data(), &record.header,
                                     sizeof record.header);

                    for (u32 at = 0; at < record.header.attributes_length; ++at) {
                        payload[sizeof record.header + at] = record.attributes[at];
                    }

                    return static_cast<i32>(total);
                }

                return 0;
            }
        };
    } // namespace

    bool init_devd() {
        return register_netlink_handler(device_event_handler::descriptor) &&
               register_netlink_handler(device_list_handler::descriptor) &&
               hw::register_device_event_listener(&device_available);
    }

    core::task<void> step_devd(astia::init::context&) {
        co_return init_devd() ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::net

ASTIA_INIT_STEP(subsystems, devd, astia::net::step_devd, "netlink")
