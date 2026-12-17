#include "hdlc.hpp"

namespace astia::ppp {
    namespace {
        bool must_escape(u8 octet, u32 accm) {
            if (octet == flag_sequence || octet == control_escape)
                return true;

            return octet < 0x20 && (accm & (1u << octet)) != 0;
        }
    } // namespace

    encode_result encode(span<u8> out, u16 protocol, span<const u8> info, u32 send_accm) {
        const u8 header[4] = {0xff, 0x03, static_cast<u8>(protocol >> 8),
                              static_cast<u8>(protocol)};

        u16 fcs = fcs_update(initial_fcs, header, sizeof header);

        fcs = fcs_update(fcs, info.data(), info.size());
        fcs ^= 0xffff;

        const u8 trailer[2] = {static_cast<u8>(fcs & 0xff), static_cast<u8>(fcs >> 8)};

        usz at = 0;

        const auto put_raw = [&out, &at](u8 octet) {
            if (at < out.size())
                out.data()[at] = octet;

            ++at;
        };

        const auto put = [&put_raw, send_accm](u8 octet) {
            if (must_escape(octet, send_accm)) {
                put_raw(control_escape);
                put_raw(static_cast<u8>(octet ^ escape_xor));

                return;
            }

            put_raw(octet);
        };

        put_raw(flag_sequence);

        for (usz index = 0; index < sizeof header; ++index) {
            put(header[index]);
        }

        for (usz index = 0; index < info.size(); ++index) {
            put(info.data()[index]);
        }

        put(trailer[0]);
        put(trailer[1]);

        put_raw(flag_sequence);

        if (at > out.size())
            return {};

        return {at, true};
    }

    void decoder::append(u8 octet) {
        if (_overflow)
            return;

        if (_length >= sizeof _buffer) {
            _overflow = true;

            return;
        }

        _buffer[_length++] = octet;
    }

    bool decoder::finish() {
        if (_overflow || _escaped)
            return false;

        if (_length < minimum_frame)
            return false;

        if (!fcs_valid(_buffer, _length))
            return false;

        usz at = 0;

        // Address and control are optional on input (ACFC).
        if (_length >= 2 && _buffer[0] == 0xff && _buffer[1] == 0x03)
            at = 2;

        const usz end = _length - 2; // the FCS is excluded

        if (at >= end)
            return false;

        u16 protocol = _buffer[at++];

        // An odd first octet means the protocol field was compressed.
        if ((protocol & 1u) == 0) {
            if (at >= end)
                return false;

            protocol = static_cast<u16>((protocol << 8) | _buffer[at++]);
        }

        if (end - at > sizeof _information)
            return false;

        _protocol           = protocol;
        _information_length = end - at;

        for (usz index = 0; index < _information_length; ++index) {
            _information[index] = _buffer[at + index];
        }

        return true;
    }

    bool decoder::feed(u8 octet) {
        if (octet == flag_sequence) {
            const bool complete = _started && finish();

            _started  = true;
            _escaped  = false;
            _overflow = false;
            _length   = 0;

            return complete;
        }

        if (!_started)
            return false;

        if (_escaped) {
            _escaped = false;

            // An escaped flag was handled above: it aborts the frame.
            append(static_cast<u8>(octet ^ escape_xor));

            return false;
        }

        if (octet == control_escape) {
            _escaped = true;

            return false;
        }

        // Received control characters the peer mapped are removed before
        // the FCS runs.
        if (octet < 0x20 && (_receive_accm & (1u << octet)) != 0)
            return false;

        append(octet);

        return false;
    }
} // namespace astia::ppp
