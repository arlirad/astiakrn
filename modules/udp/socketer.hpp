#pragma once

#include <astia/fs/socket.hpp>
#include <astia/fs/socketer.hpp>

#include "proto/udp.hpp"

namespace astia::udp {
    /// AF_INET/SOCK_DGRAM factory.  One module instance registers it; every
    /// create() allocates a transport socket from the fixed UDP table.
    class socketer final : public fs::socketer {
        public:
        explicit socketer(udp_protocol& owner) : _owner(owner) {}

        u16 family() const override {
            return AF_INET;
        }

        u32 type() const override {
            return SOCK_DGRAM;
        }

        core::task<mm::shptr<fs::file>> create(u32           protocol,
                                               core::cltoken token = {}) override;

        private:
        udp_protocol& _owner;
    };
} // namespace astia::udp
