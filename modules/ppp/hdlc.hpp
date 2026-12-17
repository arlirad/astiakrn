#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::ppp {
    /// HDLC framing for PPP over asynchronous serial lines (RFC 1662).
    inline constexpr u8 flag_sequence  = 0x7e;
    inline constexpr u8 control_escape = 0x7d;
    inline constexpr u8 escape_xor     = 0x20;

    inline constexpr u16 initial_fcs = 0xffff;
    inline constexpr u16 good_fcs    = 0xf0b8;

    /// Default maximum receive unit (RFC 1661 default MRU).
    inline constexpr usz default_mru = 1500;

    /// Update a running FCS-16 (the reflected x^16 + x^12 + x^5 + x^0
    /// polynomial, init 0xffff, transmitted complemented).
    constexpr u16 fcs_update(u16 fcs, const u8* data, usz length) {
        for (usz index = 0; index < length; ++index) {
            fcs ^= data[index];

            for (u32 bit = 0; bit < 8; ++bit) {
                fcs = (fcs & 1u) != 0 ? static_cast<u16>((fcs >> 1) ^ 0x8408u)
                                      : static_cast<u16>(fcs >> 1);
            }
        }

        return fcs;
    }

    /// The good final FCS: feeding the received FCS through the update
    /// leaves exactly this value.
    constexpr bool fcs_valid(const u8* data, usz length) {
        return fcs_update(initial_fcs, data, length) == good_fcs;
    }

    struct encode_result {
        usz  length = 0;
        bool ok     = false;
    };

    /// Write one HDLC frame: an opening flag, the escaped address, control,
    /// protocol, information and FCS, and a closing flag.  `send_accm` marks
    /// the octets the peer asked us to escape (in addition to the flag and
    /// control escape, which are always escaped).  Fails, writing nothing
    /// usable, when `out` cannot hold the worst case.
    encode_result encode(span<u8> out, u16 protocol, span<const u8> info,
                         u32 send_accm = 0xffffffff);

    /// Incremental receiver: feed octets as they arrive, get complete
    /// validated frames.  Handles address/control and protocol field
    /// compression on input, the receive ACCM, aborted frames, bad FCS and
    /// oversized frames.
    class decoder {
        public:
        /// address + control (2) + protocol (2) + MRU + FCS (2)
        static constexpr usz max_frame = 6 + default_mru;

        /// Feed one octet.  True when a complete frame with a good FCS
        /// was just received; it is then available through protocol()
        /// and information() until the next octet is fed.
        bool feed(u8 octet);

        u16 protocol() const {
            return _protocol;
        }

        span<const u8> information() const {
            return span<const u8>(_information, _information_length);
        }

        /// Octets we must escape when sending: negotiated by LCP.
        void set_send_accm(u32 accm) {
            _send_accm = accm;
        }

        u32 send_accm() const {
            return _send_accm;
        }

        /// Octets the peer asked to be escaped in what it sends us.
        void set_receive_accm(u32 accm) {
            _receive_accm = accm;
        }

        u32 receive_accm() const {
            return _receive_accm;
        }

        private:
        static constexpr usz minimum_frame = 4; // protocol + FCS

        void append(u8 octet);
        bool finish();

        u8   _buffer[max_frame]{};
        usz  _length   = 0;
        bool _started  = false;
        bool _escaped  = false;
        bool _overflow = false;

        u16 _protocol = 0;
        u8  _information[default_mru]{};
        usz _information_length = 0;

        u32 _send_accm    = 0xffffffff;
        u32 _receive_accm = 0xffffffff;
    };
} // namespace astia::ppp
