#include "socketer.hpp"

#include <astia/log.hpp>

#include "socket.hpp"

namespace astia::tcp {
    core::task<mm::shptr<fs::file>> socketer::create(u32, core::cltoken) {
        auto value = make_socket(_owner);
        if (!value)
            co_return error_t::enomem;

        astia::log::info("TCPDIAG create file=%x", value.get());

        co_return value;
    }
} // namespace astia::tcp
