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

    /// IP-level ancillary data: the receiving interface, the local address
    /// the kernel picked, and the packet's destination address (IPv4, in
    /// network byte order).  A sendmsg control message carries only the
    /// first two.
    struct ip_pktinfo {
        u32 ifindex  = 0;
        u32 spec_dst = 0;
        u32 addr     = 0;
    };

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
        ip_pktinfo              pktinfo{};
        bool                    has_pktinfo = false;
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

    inline u64 load_option_bytes(span<const u8> value, usz offset, usz width) {
        u64 result = 0;

        for (usz index = 0; index < width; ++index) {
            result |= static_cast<u64>(value.data()[offset + index]) << (index * 8);
        }

        return result;
    }

    inline long store_option_bytes(span<u8> value, u64 input, usz width, u32& length) {
        length = static_cast<u32>(width);

        const usz copied = value.size() < width ? value.size() : width;

        for (usz index = 0; index < copied; ++index) {
            value.data()[index] = static_cast<u8>(input >> (index * 8));
        }

        return 0;
    }

    inline long write_option_value(span<u8> value, u64 input, usz width, u32& length) {
        return store_option_bytes(value, input, width, length);
    }

    /// Common socket identity.  Both concrete bases below derive from
    /// `file`, so an `open_file` can hand out a socket through the stable
    /// `as_dgram_sock()` / `as_stream_sock()` capability without RTTI.
    class socket : public file {
        public:
        virtual u16 family() const      = 0;
        virtual u32 socket_type() const = 0;

        /// Read one option into the caller's buffer.  A buffer shorter than
        /// the option truncates the copy and `length` still reports the full
        /// option size; that is the documented getsockopt rule here.
        virtual long getsockopt(u32 level, u32 name, span<u8> value, u32& length) {
            return get_socket_option(level, name, value, length);
        }

        /// Apply one option from the caller's wire bytes.
        virtual long setsockopt(u32 level, u32 name, span<const u8> value) {
            return set_socket_option(level, name, value);
        }

        /// Linger requested by SO_LINGER, and whether close must abort.
        bool linger_enabled() const {
            return _linger_onoff != 0;
        }

        bool linger_abort() const {
            return _linger_onoff != 0 && _linger_seconds == 0;
        }

        u64 receive_timeout_ns() const {
            return _rcvtimeo_ns;
        }

        u64 send_timeout_ns() const {
            return _sndtimeo_ns;
        }

        u32 receive_buffer_bytes() const {
            return _rcvbuf;
        }

        u32 send_buffer_bytes() const {
            return _sndbuf;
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

        protected:
        /// One place for every SOL_SOCKET option the kernel stores.  A
        /// backend that owns a name (SO_SNDBUF on AF_UNIX, TCP keepalive)
        /// answers it first and delegates the rest here.
        long set_socket_option(u32 level, u32 name, span<const u8> value) {
            if (level != SOL_SOCKET)
                return -ENOPROTOOPT;

            switch (name) {
            case SO_LINGER:
                if (value.size() != 2 * sizeof(u32))
                    return -EINVAL;

                _linger_onoff =
                    static_cast<i32>(load_option_bytes(value, 0, sizeof(u32)));
                _linger_seconds =
                    static_cast<i32>(load_option_bytes(value, sizeof(u32), sizeof(u32)));

                return 0;
            case SO_RCVTIMEO:
            case SO_SNDTIMEO: {
                if (value.size() != 2 * sizeof(u64))
                    return -EINVAL;

                const u64 seconds = load_option_bytes(value, 0, sizeof(u64));
                const u64 micros  = load_option_bytes(value, sizeof(u64), sizeof(u64));

                if (micros >= microseconds_per_second)
                    return -EINVAL;

                const u64 nanoseconds = seconds > (~u64{0} / nanoseconds_per_second) /
                                                      nanoseconds_per_microsecond
                                            ? ~u64{0}
                                            : seconds * nanoseconds_per_second +
                                                  micros * nanoseconds_per_microsecond;

                if (name == SO_RCVTIMEO) {
                    _rcvtimeo_sec  = seconds;
                    _rcvtimeo_usec = micros;
                    _rcvtimeo_ns   = nanoseconds;
                }
                else {
                    _sndtimeo_sec  = seconds;
                    _sndtimeo_usec = micros;
                    _sndtimeo_ns   = nanoseconds;
                }

                return 0;
            }
            case SO_RCVBUF:
            case SO_SNDBUF: {
                u32 setting = 0;

                if (read_option_word(value, setting) < 0)
                    return -EINVAL;

                if (name == SO_RCVBUF)
                    _rcvbuf = setting;
                else
                    _sndbuf = setting;

                return 0;
            }
            default:
                return -ENOPROTOOPT;
            }
        }

        long get_socket_option(u32 level, u32 name, span<u8> value, u32& length) const {
            if (level != SOL_SOCKET)
                return -ENOPROTOOPT;

            switch (name) {
            case SO_LINGER: {
                length = 2 * sizeof(u32);

                const usz copied = value.size() < length ? value.size() : length;

                for (usz index = 0; index < copied; ++index) {
                    const u32 component = index < sizeof(u32)
                                              ? static_cast<u32>(_linger_onoff)
                                              : static_cast<u32>(_linger_seconds);
                    const usz shift     = (index % sizeof(u32)) * 8;

                    value.data()[index] = static_cast<u8>(component >> shift);
                }

                return 0;
            }
            case SO_RCVTIMEO:
                return store_timeval(value, _rcvtimeo_sec, _rcvtimeo_usec, length);
            case SO_SNDTIMEO:
                return store_timeval(value, _sndtimeo_sec, _sndtimeo_usec, length);
            case SO_RCVBUF:
                return write_option_word(value, _rcvbuf, length);
            case SO_SNDBUF:
                return write_option_word(value, _sndbuf, length);
            default:
                return -ENOPROTOOPT;
            }
        }

        private:
        static long store_timeval(span<u8> value, u64 seconds, u64 micros, u32& length) {
            length = 2 * sizeof(u64);

            const usz copied = value.size() < length ? value.size() : length;

            for (usz index = 0; index < copied; ++index) {
                const u64 component = index < sizeof(u64) ? seconds : micros;
                const usz shift     = (index % sizeof(u64)) * 8;

                value.data()[index] = static_cast<u8>(component >> shift);
            }

            return 0;
        }

        i32 _linger_onoff   = 0;
        i32 _linger_seconds = 0;
        u64 _rcvtimeo_sec   = 0;
        u64 _rcvtimeo_usec  = 0;
        u64 _rcvtimeo_ns    = 0;
        u64 _sndtimeo_sec   = 0;
        u64 _sndtimeo_usec  = 0;
        u64 _sndtimeo_ns    = 0;
        u32 _rcvbuf         = 0;
        u32 _sndbuf         = 0;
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
                                            const ip_pktinfo& ip, core::cltoken token = {},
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

        /// Inspect the next bytes without removing them (MSG_PEEK).  The
        /// default reports the request as unsupported: a backend must never
        /// silently consume data that the caller only asked to look at.
        virtual core::task<message> peekmsg(span<u8> data, core::cltoken token = {}) {
            (void) data;
            (void) token;

            message result{};

            result.length = -EOPNOTSUPP;

            co_return result;
        }
    };
} // namespace astia::fs
