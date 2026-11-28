#include "socketer.hpp"

#include "fs_socket.hpp"

namespace astia::tcp {
    core::task<mm::shptr<fs::file>> socketer::create(core::cltoken) {
        auto value = make_fs_socket(_owner);
        if (!value)
            co_return error_t::enomem;

        co_return value;
    }
} // namespace astia::tcp
