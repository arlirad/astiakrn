#include "raw_socketer.hpp"

#include "raw_socket.hpp"

namespace astia::ip {
    u16 raw_socketer::family() const {
        return AF_INET;
    }

    u32 raw_socketer::type() const {
        return SOCK_RAW;
    }

    core::task<mm::shptr<fs::file>> raw_socketer::create(u32 protocol, core::cltoken) {
        auto value = make_raw_socket(protocol);
        if (!value)
            co_return error_t::enomem;

        co_return value;
    }
} // namespace astia::ip
