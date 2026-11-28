#pragma once

#include <astia/common.hpp>

namespace astia::core::name {
    /// Fixed-capacity device name produced by the typed allocators.  The
    /// counter state lives in the kernel's name.cpp, so loadable modules share
    /// one sequence per kind instead of each image owning a copy.
    struct device_name {
        static constexpr usz capacity = 16;

        char text[capacity]{};
        bool assigned = false;

        const char* c_str() const {
            return text;
        }

        explicit operator bool() const {
            return assigned;
        }
    };

    /// Name families.  `allocate` is the runtime seam exported to modules;
    /// the typed helpers below only forward their enum value to it.
    enum class category : u8 { network, terminal };

    enum class network : u8 {
        ethernet,
        loopback,
        point_to_point,
        tunnel,
    };

    enum class terminal : u8 {
        virtual_tty,
        serial,
    };

    bool allocate(category kind, u8 subkind, char* buffer, usz capacity);

    template <network Kind>
    device_name get_network() {
        device_name value{};

        value.assigned = allocate(category::network, static_cast<u8>(Kind), value.text,
                                  sizeof value.text);

        return value;
    }

    template <terminal Kind>
    device_name get_terminal() {
        device_name value{};

        value.assigned = allocate(category::terminal, static_cast<u8>(Kind), value.text,
                                  sizeof value.text);

        return value;
    }

    /// Fill `buffer` with the next name generated for `pattern`.
    ///
    /// The pattern holds exactly one '%': the counter is rendered there and
    /// any prefix or suffix is kept verbatim.  `name_letter_increment`
    /// produces a..z, aa..az, ba..; `name_number_increment` produces 0, 1,
    /// 2..  Each pattern has its own counter, shared process-wide and
    /// serialised.  Returns false for a malformed pattern or when the
    /// rendered name does not fit.
    bool name_letter_increment(char* buffer, usz capacity, const char* pattern);
    bool name_number_increment(char* buffer, usz capacity, const char* pattern);
} // namespace astia::core::name
