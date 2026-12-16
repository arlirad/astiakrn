#pragma once

#include <astia/fs/socketer.hpp>

namespace astia::ip {
    /// AF_INET/SOCK_RAW factory.  The protocol number from socket(2) selects
    /// which IPv4 datagrams the created socket receives and sends.
    class raw_socketer final : public fs::socketer {
        public:
        u16 family() const override;

        u32 type() const override;

        core::task<mm::shptr<fs::file>> create(u32           protocol,
                                               core::cltoken token = {}) override;
    };
} // namespace astia::ip
