#pragma once

#include <astia/api/aio.h>
#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/fs/file.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/span.hpp>

namespace astia::proc {
    class process;
}

namespace astia::io {
    class request;
}

namespace astia::fs {
    struct unix_control;

    /// Result of one receive: data length (negative errno on failure), the
    /// sender/peer address, and any passed control message.  A datagram
    /// socket that truncated the copy reports the full datagram length in
    /// `datagram_length`; a byte stream leaves it zero.
    struct message {
        i64                     length = 0;
        astia_sockaddr          source{};
        mm::shptr<unix_control> control{};
        u32                     flags           = 0;
        u32                     datagram_length = 0;
    };

    /// Result of one accept: an installed descriptor or negative errno, plus
    /// the peer address the listener recorded.
    struct accepted {
        i64             fd = -1;
        mm::shptr<file> handle{};
        astia_sockaddr  peer{};
    };

    inline long read_option_word(span<const u8> value, u32& out) {
        if (value.size() != sizeof(u32))
            return -EINVAL;

        u32 result = 0;

        for (u32 index = 0; index < sizeof result; ++index) {
            result |= static_cast<u32>(value.data()[index]) << (index * 8);
        }

        out = result;

        return 0;
    }

    inline long write_option_word(span<u8> value, u32 input, u32& length) {
        length = sizeof input;

        const usz copied = value.size() < sizeof input ? value.size() : sizeof input;

        for (usz index = 0; index < copied; ++index) {
            value.data()[index] = static_cast<u8>(input >> (index * 8));
        }

        return 0;
    }

    /// Common socket identity.  Both concrete bases below derive from
    /// `file`, so an `open_file` can hand out a socket through the stable
    /// `as_dgram_sock()` / `as_stream_sock()` capability without RTTI.
    class socket : public file {
        public:
        virtual u16 family() const      = 0;
        virtual u32 socket_type() const = 0;

        /// Read one option into the caller's buffer.  `length` starts at the
        /// buffer capacity and returns the bytes the backend wrote; a short
        /// buffer truncates, matching the caller-visible getsockopt rule.
        virtual long getsockopt(u32 level, u32 name, span<u8> value, u32& length) = 0;

        /// Apply one option from the caller's wire bytes.  Backends that do
        /// not implement an option keep the default -ENOPROTOOPT.
        virtual long setsockopt([[maybe_unused]] u32 level, [[maybe_unused]] u32 name,
                                [[maybe_unused]] span<const u8> value) {
            return -ENOPROTOOPT;
        }

        /// Report the bound local or connected peer address in the same
        /// wire layout bind() accepts.  Backends that cannot report it keep
        /// the default -EOPNOTSUPP.
        virtual long local_address([[maybe_unused]] astia_sockaddr& out) const {
            return -EOPNOTSUPP;
        }

        virtual long peer_address([[maybe_unused]] astia_sockaddr& out) const {
            return -EOPNOTSUPP;
        }
    };

    /// Datagram contract.  Every data operation is one task: the caller
    /// awaits the method instead of preparing state and submitting later.
    class dgram_sock : public socket {
        public:
        optional<dgram_sock&> as_dgram_sock() override {
            return *this;
        }

        virtual long bind(const astia_sockaddr& address,
                          const char*           canonical = nullptr)    = 0;
        virtual long connect(const astia_sockaddr& address,
                             const char*           canonical = nullptr) = 0;

        /// Async connect for backends that must wait (route discovery, TCP
        /// handshake).  Synchronous backends inherit the direct call.
        virtual core::task<long> connect_async(const astia_sockaddr& address,
                                               const char*           canonical,
                                               core::cltoken         token) {
            (void) token;

            co_return connect(address, canonical);
        }

        virtual core::task<i64>     sendto(span<const u8>        data,
                                           const astia_sockaddr& destination,
                                           core::cltoken         token    = {},
                                           bool                  nonblock = false)                     = 0;
        virtual core::task<message> recvfrom(span<u8> data, core::cltoken token = {}) = 0;

        virtual core::task<i64>     sendmsg(span<const u8>                 data,
                                            const astia_sockaddr*          destination,
                                            const mm::shptr<unix_control>& control,
                                            core::cltoken                  token = {},
                                            bool nonblock = false)                   = 0;
        virtual core::task<message> recvmsg(span<u8> data, core::cltoken token = {}) = 0;
    };

    /// Stream contract: connect/listen/accept plus a byte stream, half-close
    /// and control messages.
    class stream_sock : public socket {
        public:
        optional<stream_sock&> as_stream_sock() override {
            return *this;
        }

        virtual long                 bind(const astia_sockaddr& address,
                                          const char*           canonical = nullptr)    = 0;
        virtual long                 listen(u32 backlog)                      = 0;
        virtual core::task<accepted> accept(core::cltoken token = {})         = 0;
        virtual long                 connect(const astia_sockaddr& address,
                                             const char*           canonical = nullptr) = 0;
        virtual long                 shutdown(u32 how)                        = 0;

        virtual core::task<long> connect_async(const astia_sockaddr& address,
                                               const char*           canonical,
                                               core::cltoken         token) {
            (void) token;

            co_return connect(address, canonical);
        }

        virtual core::task<i64>     sendmsg(span<const u8>                 data,
                                            const mm::shptr<unix_control>& control,
                                            core::cltoken                  token = {})                = 0;
        virtual core::task<message> recvmsg(span<u8> data, core::cltoken token = {}) = 0;
    };
} // namespace astia::fs
