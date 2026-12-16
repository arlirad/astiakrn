#pragma once

#include <astia/fs/socket.hpp>
#include <astia/fs/socketer.hpp>

#include "proto/tcp.hpp"

namespace astia::tcp {
    class socketer final : public fs::socketer {
        public:
        explicit socketer(tcp_protocol& owner) : _owner(owner) {}

        u16 family() const override {
            return AF_INET;
        }

        u32 type() const override {
            return SOCK_STREAM;
        }

        core::task<mm::shptr<fs::file>> create(u32           protocol,
                                               core::cltoken token = {}) override;

        private:
        tcp_protocol& _owner;
    };
} // namespace astia::tcp
