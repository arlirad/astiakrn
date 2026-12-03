#include <astia/net/checksum.hpp>
#include <astia/net/packet_view.hpp>

#include "support/test.hpp"

namespace {
    using astia::span;
    using astia::u32;
    using astia::u8;
    using astia::usz;
    using astia::net::packet_view;

    /// 16 declared bytes in front of 48 bytes of padding, all in one backing
    /// span.  The padding is patterned so a read past the packet boundary is
    /// visible in the results.
    struct padded_packet {
        u8 backing[64]{};

        padded_packet() {
            for (usz index = 0; index < sizeof backing; ++index) {
                backing[index] = static_cast<u8>(index + 1);
            }
        }

        packet_view view(u32 declared) const {
            packet_view result{};

            result.first       = span<const u8>(backing, sizeof backing);
            result.length      = declared;
            result.wire_length = declared;

            return result;
        }
    };

    u8 byte_at(const packet_view& view, u32 offset) {
        u8 value = 0;

        (void) view.peek(offset, &value, 1);

        return value;
    }
} // namespace

ASTIA_TEST(packet_view_remaining_is_clamped_by_declared_length) {
    padded_packet     padded;
    const packet_view view = padded.view(16);

    ASTIA_CHECK(view.valid());
    ASTIA_CHECK(!view.empty());
    ASTIA_CHECK(view.remaining() == 16);
    ASTIA_CHECK(view.copy_to(nullptr, 0) == false);
}

ASTIA_TEST(packet_view_slice_stops_at_declared_length) {
    padded_packet     padded;
    const packet_view view = padded.view(16);

    const packet_view inside = view.slice(8, 8);

    ASTIA_CHECK(inside.remaining() == 8);
    ASTIA_CHECK(byte_at(inside, 7) == 16);

    ASTIA_CHECK(view.slice(16, 1).empty());
    ASTIA_CHECK(view.slice(8, 9).empty());
    ASTIA_CHECK(view.slice(17, 0).empty());
    ASTIA_CHECK(view.slice(0, 17).empty());

    const packet_view at_end = view.slice(16, 0);

    ASTIA_CHECK(at_end.empty());
    ASTIA_CHECK(at_end.length == 0);
}

ASTIA_TEST(packet_view_slice_overflow_is_rejected) {
    padded_packet     padded;
    const packet_view view = padded.view(16);

    ASTIA_CHECK(view.slice(0xffffffffu, 1).empty());
    ASTIA_CHECK(view.slice(0xfffffff0u, 0x20).empty());
    ASTIA_CHECK(view.slice(0xffffffffu, 0xffffffffu).empty());
    ASTIA_CHECK(view.slice(0, 0xffffffffu).empty());
    ASTIA_CHECK(view.valid());
    ASTIA_CHECK(view.remaining() == 16);
}

ASTIA_TEST(packet_view_advance_stops_at_declared_length) {
    padded_packet padded;
    packet_view   view = padded.view(16);

    ASTIA_CHECK(!view.advance(17));
    ASTIA_CHECK(!view.advance(0xffffffffu));
    ASTIA_CHECK(view.length == 16);
    ASTIA_CHECK(view.remaining() == 16);

    ASTIA_CHECK(view.advance(4));
    ASTIA_CHECK(view.length == 12);
    ASTIA_CHECK(view.remaining() == 12);
    ASTIA_CHECK(byte_at(view, 0) == 5);

    ASTIA_CHECK(view.advance(12));
    ASTIA_CHECK(view.empty());
    ASTIA_CHECK(view.length == 0);

    ASTIA_CHECK(!view.advance(1));
}

ASTIA_TEST(packet_view_exact_end_advance_leaves_empty_view) {
    padded_packet padded;

    {
        packet_view view = padded.view(16);

        ASTIA_CHECK(view.advance(16));
        ASTIA_CHECK(view.empty());
        ASTIA_CHECK(view.length == 0);
        ASTIA_CHECK(view.remaining() == 0);
        ASTIA_CHECK(view.first.size() == sizeof padded.backing - 16);
        ASTIA_CHECK(view.advance(0));
        ASTIA_CHECK(view.empty());
    }

    {
        packet_view view{};

        view.first  = span<const u8>(padded.backing, 16);
        view.length = 16;

        ASTIA_CHECK(view.advance(16));
        ASTIA_CHECK(view.empty());
        ASTIA_CHECK(view.length == 0);
        ASTIA_CHECK(view.first.size() == 0);
        ASTIA_CHECK(view.second.size() == 0);
    }

    {
        packet_view view{};

        ASTIA_CHECK(view.valid());
        ASTIA_CHECK(view.empty());
        ASTIA_CHECK(view.remaining() == 0);
        ASTIA_CHECK(view.advance(0));
        ASTIA_CHECK(!view.advance(1));
        ASTIA_CHECK(view.slice(0, 0).empty());
        ASTIA_CHECK(view.slice(0, 1).empty());
    }
}

ASTIA_TEST(packet_view_copy_to_stops_at_declared_length) {
    padded_packet     padded;
    const packet_view view = padded.view(16);

    u8 out[64]{};

    for (usz index = 0; index < sizeof out; ++index) {
        out[index] = 0xa5;
    }

    ASTIA_CHECK(!view.copy_to(out, 17));
    ASTIA_CHECK(out[0] == 0xa5);
    ASTIA_CHECK(view.copy_to(out, 16));

    for (usz index = 0; index < 16; ++index) {
        ASTIA_CHECK(out[index] == static_cast<u8>(index + 1));
    }

    ASTIA_CHECK(out[16] == 0xa5);
}

ASTIA_TEST(packet_view_split_backing_is_bounded_by_length) {
    u8 first[]  = {1, 2, 3};
    u8 second[] = {4, 5, 6, 7, 8};

    packet_view view{};

    view.first       = span<const u8>(first, sizeof first);
    view.second      = span<const u8>(second, sizeof second);
    view.length      = 5;
    view.wire_length = 8;

    ASTIA_CHECK(view.valid());
    ASTIA_CHECK(view.remaining() == 5);
    ASTIA_CHECK(view.slice(2, 4).empty());

    const packet_view across = view.slice(2, 3);

    u8 out[3]{};

    ASTIA_CHECK(across.remaining() == 3);
    ASTIA_CHECK(across.copy_to(out, 3));
    ASTIA_CHECK(out[0] == 3 && out[1] == 4 && out[2] == 5);

    ASTIA_CHECK(view.advance(3));
    ASTIA_CHECK(view.remaining() == 2);
    ASTIA_CHECK(byte_at(view, 1) == 5);
    ASTIA_CHECK(!view.advance(3));
}

ASTIA_TEST(packet_view_invalid_backing_fails_closed) {
    padded_packet padded;
    packet_view   view = padded.view(32);

    view.first  = span<const u8>(padded.backing, 8);
    view.second = {};

    ASTIA_CHECK(!view.valid());
    ASTIA_CHECK(view.remaining() == 8);
    ASTIA_CHECK(view.slice(0, 9).empty());
    ASTIA_CHECK(!view.advance(9));
    ASTIA_CHECK(!view.copy_to(padded.backing, 9));

    u8 out[8]{};

    ASTIA_CHECK(view.copy_to(out, 8));
}

ASTIA_TEST(packet_view_checksum_ignores_padding) {
    padded_packet     padded;
    const packet_view view = padded.view(16);

    ASTIA_CHECK(astia::net::internet_checksum_value(view, 16) ==
                astia::net::internet_checksum_value(padded.backing, 16));
    ASTIA_CHECK(astia::net::internet_checksum_value(view, 64) ==
                astia::net::internet_checksum_value(padded.backing, 16));
}

// Negative control: the pre-fix bounds accepted this request because they used
// the backing span size.  Both predicates stay in the test so reverting the
// bound to the span total fails here.
ASTIA_TEST(packet_view_negative_control_backing_span_bound) {
    padded_packet     padded;
    const packet_view view = padded.view(8);

    const u32 offset = 4;
    const u32 length = 8;

    const usz legacy_available = view.first.size() + view.second.size();

    ASTIA_CHECK(offset + length <= legacy_available);
    ASTIA_CHECK(offset + length > view.length);
    ASTIA_CHECK(view.slice(offset, length).empty());
    ASTIA_CHECK(view.slice(0, legacy_available).empty());
}
