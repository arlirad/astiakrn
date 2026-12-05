#include "i915_cmd.hpp"
#include "test.hpp"

namespace {
    using astia::u32;
    using astia::gfx::i915::emit_xy_src_copy;
    using astia::gfx::i915::src_copy;

    src_copy valid_copy() {
        src_copy value{};

        value.destination_gtt   = 0xA0000000;
        value.source_gtt        = 0xA0001000;
        value.destination_pitch = 7680;
        value.source_pitch      = 7680;
        value.destination_x     = 4;
        value.destination_y     = 8;
        value.source_x          = 0;
        value.source_y          = 16;
        value.width             = 12;
        value.height            = 2;

        return value;
    }
} // namespace

ASTIA_TEST(i915_xy_src_copy_encodes_the_rectangle) {
    u32 command[8]{};

    src_copy value = valid_copy();

    ASTIA_CHECK(emit_xy_src_copy(command, 8, value) == 8);
    ASTIA_CHECK(command[0] == 0x54F00006);
    ASTIA_CHECK(command[1] == 0x03CC1E00);
    ASTIA_CHECK(command[2] == 0x00080004);
    ASTIA_CHECK(command[3] == 0x0009000F);
    ASTIA_CHECK(command[4] == 0xA0000000);
    ASTIA_CHECK(command[5] == 0x00001E00);
    ASTIA_CHECK(command[6] == 0x00100000);
    ASTIA_CHECK(command[7] == 0xA0001000);
}

ASTIA_TEST(i915_xy_src_copy_rejects_invalid_rectangles) {
    u32 command[8]{};

    ASTIA_CHECK(emit_xy_src_copy(nullptr, 8, valid_copy()) == 0);
    ASTIA_CHECK(emit_xy_src_copy(command, 7, valid_copy()) == 0);

    src_copy value = valid_copy();

    value.width = 0;

    ASTIA_CHECK(emit_xy_src_copy(command, 8, value) == 0);

    value        = valid_copy();
    value.height = 0;

    ASTIA_CHECK(emit_xy_src_copy(command, 8, value) == 0);

    value                   = valid_copy();
    value.destination_pitch = 0x10000;

    ASTIA_CHECK(emit_xy_src_copy(command, 8, value) == 0);

    value               = valid_copy();
    value.destination_x = 0xFFFF;

    ASTIA_CHECK(emit_xy_src_copy(command, 8, value) == 0);

    value          = valid_copy();
    value.source_y = 0x10000;

    ASTIA_CHECK(emit_xy_src_copy(command, 8, value) == 0);
}
