#include <astia/input/event.hpp>

#include "ps2_fake_8042.hpp"
#include "ps2_mouse.hpp"
#include "support/test.hpp"
#include <initializer_list>

using astia::dev::io_port_window;
using astia::input::pointer_event;
using astia::ps2::ps2_controller;
using astia::ps2::ps2_error;
using astia::ps2::ps2_mouse;

namespace {
    struct capture_sink {
        static constexpr astia::u32 capacity = 32;

        pointer_event events[capacity]{};
        astia::u32    length = 0;
        bool          accept = true;
        astia::u32    calls  = 0;

        static bool put(void* context, pointer_event event) {
            auto& self = *static_cast<capture_sink*>(context);

            ++self.calls;

            if (!self.accept)
                return false;

            if (self.length < capacity)
                self.events[self.length++] = event;

            return true;
        }
    };

    astia::input::pointer_sink sink_for(capture_sink& capture) {
        return {&capture, capture_sink::put};
    }

    struct fixture {
        astia::test::fake_8042 fake;
        astia::dev::pio_bus    bus = astia::test::fake_ps2_bus(fake);
        io_port_window         window{bus, 0x60, 0x64};
        ps2_controller         controller{window, 64};
        capture_sink           capture;
        ps2_mouse              mouse{controller, sink_for(capture)};
    };

    void feed(ps2_mouse& mouse, std::initializer_list<astia::u8> bytes) {
        for (astia::u8 byte : bytes) {
            ASTIA_CHECK(mouse.feed(byte));
        }
    }
} // namespace

ASTIA_TEST(mouse_initialize_selects_three_byte_without_wheel_id) {
    fixture self;

    self.fake.aux_wheel = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);
    ASTIA_CHECK(self.mouse.packet_size() == 3);
}

ASTIA_TEST(mouse_initialize_selects_four_byte_after_wheel_magic) {
    fixture self;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);
    ASTIA_CHECK(self.mouse.packet_size() == 4);
}

ASTIA_TEST(mouse_three_byte_packet_and_sign_extension) {
    fixture self;

    self.fake.aux_wheel = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);

    feed(self.mouse, {0x08, 0x0A, 0x05});

    ASTIA_CHECK(self.capture.length == 1);
    ASTIA_CHECK(self.capture.events[0].dx == 10);
    ASTIA_CHECK(self.capture.events[0].dy == -5);
    ASTIA_CHECK(self.capture.events[0].buttons == 0);
    ASTIA_CHECK(self.capture.events[0].wheel == 0);

    feed(self.mouse, {0x38, 0xF6, 0xFA});

    ASTIA_CHECK(self.capture.length == 2);
    ASTIA_CHECK(self.capture.events[1].dx == -10);
    ASTIA_CHECK(self.capture.events[1].dy == 6);
}

ASTIA_TEST(mouse_button_bits_map_to_the_mask) {
    fixture self;

    self.fake.aux_wheel = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);

    feed(self.mouse, {0x09, 0x00, 0x00});
    feed(self.mouse, {0x0A, 0x00, 0x00});
    feed(self.mouse, {0x0C, 0x00, 0x00});

    ASTIA_CHECK(self.capture.length == 3);
    ASTIA_CHECK(self.capture.events[0].buttons == astia::input::pointer_button::left);
    ASTIA_CHECK(self.capture.events[1].buttons == astia::input::pointer_button::right);
    ASTIA_CHECK(self.capture.events[2].buttons == astia::input::pointer_button::middle);
}

ASTIA_TEST(mouse_overflow_saturates_with_the_sign_bit) {
    fixture self;

    self.fake.aux_wheel = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);

    // X overflow with the negative sign.
    feed(self.mouse, {0x58, 0x00, 0x00});

    ASTIA_CHECK(self.capture.length == 1);
    ASTIA_CHECK(self.capture.events[0].dx == -256);

    // Y overflow with the negative sign: the device reports up, the input
    // vocabulary is screen oriented.
    feed(self.mouse, {0xA8, 0x00, 0x00});

    ASTIA_CHECK(self.capture.length == 2);
    ASTIA_CHECK(self.capture.events[1].dy == 256);

    // X overflow positive.
    feed(self.mouse, {0x48, 0x00, 0x00});

    ASTIA_CHECK(self.capture.length == 3);
    ASTIA_CHECK(self.capture.events[2].dx == 255);

    // Y overflow positive.
    feed(self.mouse, {0x88, 0x00, 0x00});

    ASTIA_CHECK(self.capture.length == 4);
    ASTIA_CHECK(self.capture.events[3].dy == -255);
}

ASTIA_TEST(mouse_rejects_out_of_sync_first_bytes) {
    fixture self;

    self.fake.aux_wheel = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);

    // Bit 3 clear: dropped, and the following bytes still assemble a packet.
    feed(self.mouse, {0x01, 0x02, 0x03});
    ASTIA_CHECK(self.capture.length == 0);

    feed(self.mouse, {0x08, 0x05, 0x05});
    ASTIA_CHECK(self.capture.length == 1);
    ASTIA_CHECK(self.capture.events[0].dx == 5);
    ASTIA_CHECK(self.capture.events[0].dy == -5);
}

ASTIA_TEST(mouse_four_byte_wheel_and_extra_buttons) {
    fixture self;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);
    ASTIA_CHECK(self.mouse.packet_size() == 4);

    feed(self.mouse, {0x08, 0x00, 0x00, 0x01});
    feed(self.mouse, {0x08, 0x00, 0x00, 0x0F});
    feed(self.mouse, {0x08, 0x00, 0x00, 0x30});

    ASTIA_CHECK(self.capture.length == 3);
    ASTIA_CHECK(self.capture.events[0].wheel == 1);
    ASTIA_CHECK(self.capture.events[1].wheel == -1);
    ASTIA_CHECK(
        self.capture.events[2].buttons ==
        (astia::input::pointer_button::extra_1 | astia::input::pointer_button::extra_2));
}

ASTIA_TEST(mouse_irq_drains_only_auxiliary_bytes) {
    fixture self;

    self.fake.aux_wheel = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);

    self.fake.queue_aux(0x08);
    self.fake.queue_aux(0x01);
    self.fake.queue_aux(0x02);
    self.fake.queue_keyboard(0x1C);

    ASTIA_CHECK(self.mouse.irq() == 3);
    ASTIA_CHECK(self.capture.length == 1);

    astia::u8 byte = 0;

    ASTIA_CHECK(self.controller.read_scan_code(byte));
    ASTIA_CHECK(byte == 0x1C);
}

ASTIA_TEST(mouse_sink_failure_propagates) {
    fixture self;

    self.fake.aux_wheel = false;
    self.capture.accept = false;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);

    ASTIA_CHECK(self.mouse.feed(0x08));
    ASTIA_CHECK(self.mouse.feed(0x01));
    ASTIA_CHECK(!self.mouse.feed(0x02));

    self.capture.accept = true;

    // The rejected packet was dropped; the next one is parsed from scratch.
    feed(self.mouse, {0x08, 0x03, 0x04});

    ASTIA_CHECK(self.capture.length == 1);
    ASTIA_CHECK(self.capture.events[0].dx == 3);
    ASTIA_CHECK(self.capture.events[0].dy == -4);
}

ASTIA_TEST(mouse_move_press_move_move_release_move) {
    fixture self;

    ASTIA_CHECK(self.mouse.initialize() == ps2_error::none);
    ASTIA_CHECK(self.mouse.packet_size() == 4);

    // Status sign bits are part of each packet: a negative X sets bit 4, a
    // negative Y sets bit 5, and the button bits are the low three.
    feed(self.mouse, {0x08, 0x14, 0x0A, 0x00});
    feed(self.mouse, {0x09, 0x00, 0x00, 0x00});
    feed(self.mouse, {0x09, 0x05, 0x05, 0x00});
    feed(self.mouse, {0x19, 0xFD, 0x02, 0x00});
    feed(self.mouse, {0x08, 0x00, 0x00, 0x00});
    feed(self.mouse, {0x28, 0x07, 0xFC, 0x00});

    ASTIA_CHECK(self.capture.length == 6);

    ASTIA_CHECK(self.capture.events[0].dx == 20);
    ASTIA_CHECK(self.capture.events[0].dy == -10);
    ASTIA_CHECK(self.capture.events[0].buttons == 0);

    ASTIA_CHECK(self.capture.events[1].dx == 0);
    ASTIA_CHECK(self.capture.events[1].dy == 0);
    ASTIA_CHECK(self.capture.events[1].buttons == astia::input::pointer_button::left);

    ASTIA_CHECK(self.capture.events[2].dx == 5);
    ASTIA_CHECK(self.capture.events[2].dy == -5);
    ASTIA_CHECK(self.capture.events[2].buttons == astia::input::pointer_button::left);

    ASTIA_CHECK(self.capture.events[3].dx == -3);
    ASTIA_CHECK(self.capture.events[3].dy == -2);
    ASTIA_CHECK(self.capture.events[3].buttons == astia::input::pointer_button::left);

    ASTIA_CHECK(self.capture.events[4].dx == 0);
    ASTIA_CHECK(self.capture.events[4].dy == 0);
    ASTIA_CHECK(self.capture.events[4].buttons == 0);

    ASTIA_CHECK(self.capture.events[5].dx == 7);
    ASTIA_CHECK(self.capture.events[5].dy == 4);
    ASTIA_CHECK(self.capture.events[5].buttons == 0);
}
