#include "lance_rx.hpp"
#include "test.hpp"

namespace {
    using namespace astia;
    namespace rx_detail = astia::plat::sparc_sun4m::lance::detail;

    constexpr u32 capacity = 1544;

    rx_detail::rx_verdict classify(u8 flags, u32 message_length) {
        return rx_detail::classify_rx_descriptor(flags, message_length, capacity);
    }
} // namespace

ASTIA_TEST(lance_rx_owned_descriptor_stops_the_walk) {
    // The device still owns it: no delivery, no recycle.
    ASTIA_CHECK(classify(rx_detail::r1_own, 0).action == rx_detail::rx_action::stop);
    ASTIA_CHECK(classify(rx_detail::r1_own | rx_detail::r1_pok, 64).action ==
                rx_detail::rx_action::stop);
}

ASTIA_TEST(lance_rx_good_frame_is_delivered_without_the_fcs) {
    const rx_detail::rx_verdict verdict = classify(rx_detail::r1_pok, 64);

    ASTIA_CHECK(verdict.action == rx_detail::rx_action::deliver);
    ASTIA_CHECK(verdict.payload_length == 60);
}

ASTIA_TEST(lance_rx_length_word_is_masked_to_twelve_bits) {
    // R1 carries the length in the low 12 bits; the upper bits are not part
    // of it.
    const rx_detail::rx_verdict verdict = classify(rx_detail::r1_pok, 0xf064);

    ASTIA_CHECK(verdict.action == rx_detail::rx_action::deliver);
    ASTIA_CHECK(verdict.payload_length == 96);
}

ASTIA_TEST(lance_rx_short_frames_are_discarded) {
    // Four bytes or less cannot carry anything past the FCS.
    ASTIA_CHECK(classify(rx_detail::r1_pok, 4).action == rx_detail::rx_action::discard);
    ASTIA_CHECK(classify(rx_detail::r1_pok, 0).action == rx_detail::rx_action::discard);

    const rx_detail::rx_verdict verdict = classify(rx_detail::r1_pok, 5);

    ASTIA_CHECK(verdict.action == rx_detail::rx_action::deliver);
    ASTIA_CHECK(verdict.payload_length == 1);
}

ASTIA_TEST(lance_rx_oversized_frames_are_discarded) {
    ASTIA_CHECK(classify(rx_detail::r1_pok, capacity + 1).action ==
                rx_detail::rx_action::discard);

    // Exactly the buffer size still fits.
    ASTIA_CHECK(classify(rx_detail::r1_pok, capacity).action ==
                rx_detail::rx_action::deliver);
}

ASTIA_TEST(lance_rx_error_descriptors_are_discarded) {
    ASTIA_CHECK(classify(rx_detail::r1_pok | rx_detail::r1_err, 64).action ==
                rx_detail::rx_action::discard);

    // The POK bits are both required.
    ASTIA_CHECK(classify(0x01, 64).action == rx_detail::rx_action::discard);
    ASTIA_CHECK(classify(0x02, 64).action == rx_detail::rx_action::discard);
}

ASTIA_TEST(lance_rx_overrun_is_reported_separately) {
    ASTIA_CHECK(classify(rx_detail::r1_ofl, 64).action == rx_detail::rx_action::overflow);
    ASTIA_CHECK(
        classify(rx_detail::r1_pok | rx_detail::r1_err | rx_detail::r1_ofl, 64).action ==
        rx_detail::rx_action::overflow);

    // An overrun bit does not withhold a frame the device marked complete
    // and error-free; the driver mirrors the hardware's own ordering.
    const rx_detail::rx_verdict verdict =
        classify(rx_detail::r1_pok | rx_detail::r1_ofl, 64);

    ASTIA_CHECK(verdict.action == rx_detail::rx_action::deliver);
    ASTIA_CHECK(verdict.payload_length == 60);
}
