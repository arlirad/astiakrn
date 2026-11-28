#pragma once

#include <astia/fs/file.hpp>
#include <astia/fs/socket.hpp>
#include <astia/mm/shptr.hpp>

#include "proto/tcp.hpp"

namespace astia::tcp {
    mm::shptr<fs::file> make_fs_socket(tcp_protocol& owner);
} // namespace astia::tcp
