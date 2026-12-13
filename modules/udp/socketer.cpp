#include "socketer.hpp"

#include "socket.hpp"

namespace astia::udp {
    core::task<mm::shptr<fs::file>> socketer::create(u32, core::cltoken) {
        auto value = make_socket(_owner);
        if (!value)
            co_return error_t::enomem;

        co_return value;
    }
} // namespace astia::udp
