#pragma once

#include <astia/fs/file.hpp>
#include <astia/fs/socket.hpp>
#include <astia/mm/shptr.hpp>

#include "proto/udp.hpp"

namespace astia::udp {
    mm::shptr<fs::file> make_fs_socket(udp_protocol& owner);
} // namespace astia::udp
