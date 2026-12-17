#include "../hdlc.hpp"

#include <cassert>
#include <cstring>

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;
    using astia::ppp::decoder;
    using astia::ppp::encode;
    using astia::ppp::encode_result;
    using astia::ppp::fcs_update;

    constexpr u16 lcp_protocol = 0xc021;
    constexpr u16 ip_protocol  = 0x0021;

    void test_fcs_vector() {
        const u8 text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

        // CRC-16/X-25: the PPP FCS complemented over the check string.
        const u16 fcs = static_cast<u16>(
            fcs_update(astia::ppp::initial_fcs, text, sizeof text) ^ 0xffff);

        assert(fcs == 0x906e);
    }

    encode_result encode_frame(u8* buffer, usz capacity, u16 protocol,
                               span<const u8> info, u32 accm = 0xffffffff) {
        return encode(span<u8>(buffer, capacity), protocol, info, accm);
    }

    void test_round_trip() {
        const u8 info[] = {0x01, 0x01, 0x00, 0x04};

        u8 buffer[64]{};

        const encode_result encoded =
            encode_frame(buffer, sizeof buffer, lcp_protocol, span<const u8>(info, 4));

        assert(encoded.ok);
        assert(buffer[0] == 0x7e);
        assert(buffer[encoded.length - 1] == 0x7e);

        decoder link;

        bool received = false;

        for (usz index = 0; index < encoded.length; ++index) {
            received = link.feed(buffer[index]) || received;
        }

        assert(received);
        assert(link.protocol() == lcp_protocol);
        assert(link.information().size() == sizeof info);
        assert(std::memcmp(link.information().data(), info, sizeof info) == 0);
    }

    void test_escaping() {
        // Flag, escape, and control octets under the default ACCM.
        const u8 info[] = {0x7e, 0x7d, 0x03, 0x11, 0x41};

        u8 buffer[64]{};

        const encode_result encoded =
            encode_frame(buffer, sizeof buffer, ip_protocol, span<const u8>(info, 5));

        assert(encoded.ok);

        // Nothing between the flags is a raw flag, and no control octet
        // survives unescaped when the ACCM maps them.
        for (usz index = 1; index + 1 < encoded.length; ++index) {
            assert(buffer[index] != 0x7e);
            assert(buffer[index] >= 0x20 || buffer[index] == 0x7d);
        }

        decoder link;

        bool received = false;

        for (usz index = 0; index < encoded.length; ++index) {
            received = link.feed(buffer[index]) || received;
        }

        assert(received);
        assert(link.protocol() == ip_protocol);
        assert(link.information().size() == sizeof info);
        assert(std::memcmp(link.information().data(), info, sizeof info) == 0);

        // With ACCM zero the sender leaves control octets in the clear...
        const encode_result plain =
            encode_frame(buffer, sizeof buffer, ip_protocol, span<const u8>(info, 5), 0);

        assert(plain.ok);

        u32 raw_controls = 0;

        for (usz index = 1; index + 1 < plain.length; ++index) {
            if (buffer[index] < 0x20)
                ++raw_controls;
        }

        assert(raw_controls > 0);

        // ...and a receiver that maps them strips them, corrupting the FCS.
        decoder mapped;

        bool mapped_received = false;

        for (usz index = 0; index < plain.length; ++index) {
            mapped_received = mapped.feed(buffer[index]) || mapped_received;
        }

        assert(!mapped_received);

        // A receiver whose ACCM matches the sender still decodes it.
        decoder clear;

        bool clear_received = false;

        clear.set_receive_accm(0);

        for (usz index = 0; index < plain.length; ++index) {
            clear_received = clear.feed(buffer[index]) || clear_received;
        }

        assert(clear_received);
    }

    void test_bad_fcs_is_dropped() {
        const u8 info[] = {0xaa, 0xbb};

        u8 buffer[64]{};

        const encode_result encoded =
            encode_frame(buffer, sizeof buffer, ip_protocol, span<const u8>(info, 2));

        assert(encoded.ok);
        assert(encoded.length > 4);

        buffer[encoded.length - 3] ^= 0x40; // inside the FCS

        decoder link;

        bool received = false;

        for (usz index = 0; index < encoded.length; ++index) {
            received = link.feed(buffer[index]) || received;
        }

        assert(!received);
    }

    void test_escaped_flag_aborts() {
        decoder link;

        // Opening flag, one octet, an escape, then a flag: the frame is
        // aborted and the flag opens the next one.
        assert(!link.feed(0x7e));
        assert(!link.feed(0x21));
        assert(!link.feed(0x7d));

        u8 buffer[64]{};

        const u8 info[] = {0x00};

        const encode_result encoded =
            encode_frame(buffer, sizeof buffer, ip_protocol, span<const u8>(info, 1));

        assert(encoded.ok);

        bool received = false;

        for (usz index = 0; index < encoded.length; ++index) {
            received = link.feed(buffer[index]) || received;
        }

        assert(received);
        assert(link.protocol() == ip_protocol);
    }

    void test_oversized_frame_is_discarded() {
        u8 oversized[decoder::max_frame]{};

        for (u8& octet : oversized) {
            octet = 0x41;
        }

        u8 buffer[2 * decoder::max_frame + 16]{};

        const encode_result encoded =
            encode(span<u8>(buffer, sizeof buffer), ip_protocol,
                   span<const u8>(oversized, sizeof oversized), 0);

        assert(encoded.ok);

        decoder link;

        for (usz index = 0; index < encoded.length; ++index) {
            (void) link.feed(buffer[index]);
        }

        // A good frame after the oversized one is still received.
        u8 good[32]{};

        const u8 info[] = {0x42};

        const encode_result small =
            encode_frame(good, sizeof good, ip_protocol, span<const u8>(info, 1));

        assert(small.ok);

        bool received = false;

        for (usz index = 0; index < small.length; ++index) {
            received = link.feed(good[index]) || received;
        }

        assert(received);
        assert(link.information().size() == 1);
        assert(link.information().data()[0] == 0x42);
    }

    void test_compressed_fields_on_input() {
        // ACFC plus protocol field compression: protocol 0x21 (odd, so one
        // octet), one information octet, FCS.
        u8 frame[4] = {0x21, 0x45};

        u16 fcs = fcs_update(astia::ppp::initial_fcs, frame, 2);

        fcs ^= 0xffff;

        frame[2] = static_cast<u8>(fcs & 0xff);
        frame[3] = static_cast<u8>(fcs >> 8);

        const u8 bytes[6] = {0x7e, frame[0], frame[1], frame[2], frame[3], 0x7e};

        decoder link;

        // The peer did not escape its control octets in this hand-built
        // frame, so do not map them away.
        link.set_receive_accm(0);

        bool received = false;

        for (usz index = 0; index < sizeof bytes; ++index) {
            received = link.feed(bytes[index]) || received;
        }

        assert(received);
        assert(link.protocol() == 0x21);
        assert(link.information().size() == 1);
        assert(link.information().data()[0] == 0x45);
    }

    void test_back_to_back_frames() {
        u8 first[32]{};
        u8 second[32]{};

        const u8 a[] = {0x01};
        const u8 b[] = {0x02, 0x03};

        const encode_result one =
            encode_frame(first, sizeof first, lcp_protocol, span<const u8>(a, 1));
        const encode_result two =
            encode_frame(second, sizeof second, ip_protocol, span<const u8>(b, 2));

        assert(one.ok && two.ok);

        decoder link;

        u32 received = 0;

        for (usz index = 0; index < one.length; ++index) {
            received += link.feed(first[index]) ? 1u : 0u;
        }

        for (usz index = 0; index < two.length; ++index) {
            received += link.feed(second[index]) ? 1u : 0u;
        }

        assert(received == 2);
        assert(link.protocol() == ip_protocol);
        assert(link.information().size() == 2);
    }
} // namespace

int main() {
    test_fcs_vector();
    test_round_trip();
    test_escaping();
    test_bad_fcs_is_dropped();
    test_escaped_flag_aborts();
    test_oversized_frame_is_discarded();
    test_compressed_fields_on_input();
    test_back_to_back_frames();

    return 0;
}
