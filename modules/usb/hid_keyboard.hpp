#pragma once

#include <astia/input/event.hpp>

#include "mapping.hpp"
#include "usb_protocol.hpp"

#include <stddef.h>

namespace astia::usb::hid {
    constexpr uint8_t class_hid             = 3;
    constexpr uint8_t subclass_boot         = 1;
    constexpr uint8_t protocol_keyboard     = 1;
    constexpr uint8_t usage_page_keyboard   = 7;
    constexpr uint8_t usage_error_rollover  = 1;
    constexpr uint8_t usage_error_post_fail = 2;
    constexpr uint8_t usage_error_undefined = 3;
    constexpr uint8_t usage_left_control    = 0xe0;
    constexpr uint8_t usage_right_gui       = 0xe7;

    using astia::input::event_sink;
    using astia::input::key;
    using astia::input::key_event;

    enum class report_status : uint8_t { accepted, malformed, rollover, error };

    struct boot_report {
        uint8_t modifiers = 0;
        uint8_t reserved  = 0;
        uint8_t keys[6]{};
    };

    inline report_status decode_boot_report(const uint8_t* data, uint32_t length,
                                            boot_report& result) {
        result = {};

        if (data == nullptr || length < 8)
            return report_status::malformed;

        result.modifiers = data[0];
        result.reserved  = data[1];

        bool rollover = false;
        bool error    = false;

        for (unsigned i = 0; i < 6; ++i) {
            result.keys[i] = data[2 + i];

            if (result.keys[i] == usage_error_rollover)
                rollover = true;

            if (result.keys[i] == usage_error_post_fail ||
                result.keys[i] == usage_error_undefined)
                error = true;
        }

        if (rollover)
            return report_status::rollover;

        if (error)
            return report_status::error;

        return report_status::accepted;
    }

    /// Boot-protocol report decoder. It emits one event per changed key or
    /// modifier bit, press and release, and leaves locks, layout and repeat to
    /// the input core.
    class boot_keyboard {
        bool    previous_[256]{};
        uint8_t modifiers_    = 0;
        bool    synchronized_ = true;

        public:
        report_status receive(const uint8_t* data, uint32_t length, event_sink sink) {
            boot_report report{};

            const report_status status = decode_boot_report(data, length, report);

            if (status != report_status::accepted) {
                synchronized_ = false;

                // A rollover or error report means the held-key picture is
                // gone: let the consumer forget it before the next report.
                sink.desync();

                return status;
            }

            bool accepted = true;

            const uint8_t changed = static_cast<uint8_t>(modifiers_ ^ report.modifiers);

            for (unsigned bit = 0; bit < 8; ++bit) {
                if ((changed & (1u << bit)) == 0)
                    continue;

                const auto mapped = mapper<key, modifier_bit>::from(
                    modifier_bit{static_cast<uint8_t>(bit)});
                if (!mapped)
                    continue;

                accepted =
                    sink.write({mapped.value, (report.modifiers & (1u << bit)) != 0}) &&
                    accepted;
            }

            bool current[256]{};

            for (uint8_t usage : report.keys) {
                if (usage >= 4)
                    current[usage] = true;
            }

            if (!synchronized_) {
                for (bool& value : previous_) {
                    value = false;
                }

                synchronized_ = true;
            }

            for (unsigned code = 4; code < 256; ++code) {
                if (current[code] == previous_[code])
                    continue;

                const auto mapped =
                    mapper<key, usage>::from(usage{static_cast<uint8_t>(code)});
                if (mapped)
                    accepted = sink.write({mapped.value, current[code]}) && accepted;

                previous_[code] = current[code];
            }

            modifiers_ = report.modifiers;

            return accepted ? report_status::accepted : report_status::error;
        }

        uint8_t modifiers() const {
            return modifiers_;
        }

        /// Emits a release for every modifier the last report held and
        /// forgets them.  The input core keeps modifier state across a device
        /// reset, so a transport that is going away must release them
        /// explicitly or the modifier stays stuck.
        void release_modifiers(event_sink sink) {
            for (unsigned bit = 0; bit < 8; ++bit) {
                if ((modifiers_ & (1u << bit)) == 0)
                    continue;

                const auto mapped = mapper<key, modifier_bit>::from(
                    modifier_bit{static_cast<uint8_t>(bit)});
                if (mapped)
                    (void) sink.write({mapped.value, false});
            }

            modifiers_ = 0;
        }

        bool synchronized() const {
            return synchronized_;
        }
    };

    inline bool is_boot_keyboard(const interface_model& interface) {
        return interface.interface_class == class_hid &&
               interface.interface_subclass == subclass_boot &&
               interface.interface_protocol == protocol_keyboard;
    }

    inline const endpoint_model* interrupt_in_endpoint(const interface_model& interface) {
        for (unsigned i = 0; i < interface.endpoint_count; ++i) {
            const endpoint_model& endpoint = interface.endpoints[i];

            if (endpoint.in && endpoint.type == transfer_type::interrupt)
                return &endpoint;
        }

        return nullptr;
    }

    enum class device_state : uint8_t {
        detached,
        discovered,
        protocol_pending,
        running,
        stopping,
        failed
    };

    struct transport {
        void* context                          = nullptr;
        bool (*control)(void*, const setup_packet&, void*, uint32_t,
                        transfer_handle&)      = nullptr;
        bool (*interrupt_in)(void*, uint8_t, void*, uint32_t, uint8_t,
                             transfer_handle&) = nullptr;
        bool (*cancel)(void*, transfer_handle) = nullptr;
    };

    class keyboard_device {
        const device_model*    device_    = nullptr;
        const interface_model* interface_ = nullptr;
        const endpoint_model*  endpoint_  = nullptr;
        transport              transport_{};
        event_sink             sink_{};
        boot_keyboard          decoder_{};
        uint8_t                report_[8]{};
        uint8_t                interface_number_ = 0;
        uint8_t                slot_             = 0;
        transfer_handle        control_handle_{};
        transfer_handle        interrupt_handle_{};
        device_state           state_ = device_state::detached;

        bool submit_interrupt() {
            if (state_ != device_state::running || transport_.interrupt_in == nullptr ||
                endpoint_ == nullptr)
                return false;

            return transport_.interrupt_in(transport_.context, endpoint_->address,
                                           report_, sizeof report_, endpoint_->interval,
                                           interrupt_handle_);
        }

        public:
        bool discover(const device_model& device, const interface_model& interface,
                      uint8_t slot, transport transport, event_sink sink) {
            const endpoint_model* interrupt = interrupt_in_endpoint(interface);

            if (!is_boot_keyboard(interface) || !interface.hid.present ||
                interrupt == nullptr || interrupt->max_packet_size < 8 ||
                interrupt->interval == 0 || transport.control == nullptr ||
                transport.interrupt_in == nullptr)
                return false;

            device_           = &device;
            interface_        = &interface;
            endpoint_         = interrupt_in_endpoint(interface);
            interface_number_ = interface.number;
            slot_             = slot;
            transport_        = transport;
            sink_             = sink;
            state_            = device_state::discovered;

            return true;
        }

        bool start() {
            if (state_ != device_state::discovered || transport_.control == nullptr)
                return false;

            const setup_packet set_protocol{0x21, 0x0b, 0, interface_number_, 0};

            if (!transport_.control(transport_.context, set_protocol, nullptr, 0,
                                    control_handle_)) {
                state_ = device_state::failed;

                return false;
            }

            state_ = device_state::protocol_pending;

            return true;
        }

        bool control_complete(transfer_handle handle, int64_t result) {
            if (state_ != device_state::protocol_pending ||
                handle.slot != control_handle_.slot ||
                handle.generation != control_handle_.generation || result < 0)
                return false;

            control_handle_ = {};
            state_          = device_state::running;

            if (!submit_interrupt()) {
                state_ = device_state::failed;

                return false;
            }

            return true;
        }

        bool interrupt_complete(transfer_handle handle, int64_t result, uint32_t length) {
            if (state_ != device_state::running ||
                handle.slot != interrupt_handle_.slot ||
                handle.generation != interrupt_handle_.generation)
                return false;

            interrupt_handle_ = {};

            if (result < 0) {
                state_ = device_state::failed;

                return false;
            }

            const uint32_t actual = length > sizeof report_ ? sizeof report_ : length;
            const report_status status = decoder_.receive(report_, actual, sink_);

            if (status == report_status::malformed || status == report_status::error) {
                state_ = device_state::failed;

                return false;
            }

            if (!submit_interrupt()) {
                state_ = device_state::failed;

                return false;
            }

            return true;
        }

        bool stop() {
            if (state_ == device_state::detached || state_ == device_state::stopping)
                return false;

            state_ = device_state::stopping;

            bool canceled = true;

            if (control_handle_.valid() && transport_.cancel != nullptr)
                canceled =
                    transport_.cancel(transport_.context, control_handle_) && canceled;

            if (interrupt_handle_.valid() && transport_.cancel != nullptr)
                canceled =
                    transport_.cancel(transport_.context, interrupt_handle_) && canceled;

            state_            = device_state::detached;
            device_           = nullptr;
            interface_        = nullptr;
            endpoint_         = nullptr;
            transport_        = {};
            control_handle_   = {};
            interrupt_handle_ = {};

            return canceled;
        }

        bool reset() {
            const bool was_active = state_ == device_state::running ||
                                    state_ == device_state::protocol_pending;
            if (was_active)
                stop();

            return !was_active || state_ == device_state::detached;
        }

        device_state state() const {
            return state_;
        }

        uint8_t slot() const {
            return slot_;
        }

        uint8_t interface_number() const {
            return interface_number_;
        }

        const endpoint_model* endpoint() const {
            return endpoint_;
        }

        transfer_handle control_handle() const {
            return control_handle_;
        }

        transfer_handle interrupt_handle() const {
            return interrupt_handle_;
        }
    };
} // namespace astia::usb::hid
