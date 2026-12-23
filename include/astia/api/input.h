#pragma once

#include <stdint.h>

/*
 * astia/api/input.h - userspace input events for /dev/inputN.
 *
 * A key event carries the logical key identity used by the kernel input core
 * (<astia/input/key.hpp>), the press/release edge and the aggregate modifier
 * state after the edge.  A pointer sample is a group of ASTIA_INPUT_POINTER
 * records naming one field each (X, Y, WHEEL, BUTTONS), in that order.  The
 * event stream is a fixed-width record array; read() returns whole records.
 */

#define ASTIA_INPUT_ABI_VERSION 1

enum astia_input_event_type {
    ASTIA_INPUT_KEY      = 1,
    ASTIA_INPUT_OVERFLOW = 2,
    ASTIA_INPUT_POINTER  = 3,
};

enum astia_input_modifier {
    ASTIA_INPUT_SHIFT  = 1u << 0,
    ASTIA_INPUT_CTRL   = 1u << 1,
    ASTIA_INPUT_ALT    = 1u << 2,
    ASTIA_INPUT_GUI    = 1u << 3,
    ASTIA_INPUT_CAPS   = 1u << 4,
    ASTIA_INPUT_NUM    = 1u << 5,
    ASTIA_INPUT_SCROLL = 1u << 6,
};

/* ASTIA_INPUT_POINTER records: code names the field, value carries it.
 * X and Y are relative motion in screen orientation (x right, y down) and
 * WHEEL is detents away from the user; their values are signed int32 in the
 * uint32_t field.  BUTTONS is the mask after the sample. */
enum astia_input_pointer_field {
    ASTIA_INPUT_POINTER_X       = 1,
    ASTIA_INPUT_POINTER_Y       = 2,
    ASTIA_INPUT_POINTER_WHEEL   = 3,
    ASTIA_INPUT_POINTER_BUTTONS = 4,
};

enum astia_input_pointer_button {
    ASTIA_INPUT_BUTTON_LEFT    = 1u << 0,
    ASTIA_INPUT_BUTTON_RIGHT   = 1u << 1,
    ASTIA_INPUT_BUTTON_MIDDLE  = 1u << 2,
    ASTIA_INPUT_BUTTON_EXTRA_1 = 1u << 3,
    ASTIA_INPUT_BUTTON_EXTRA_2 = 1u << 4,
};

struct astia_input_event {
    uint32_t type;      /* enum astia_input_event_type */
    uint32_t code;      /* astia::input::key value for ASTIA_INPUT_KEY;
                           enum astia_input_pointer_field for ASTIA_INPUT_POINTER */
    uint32_t value;     /* 1 press, 0 release; dropped count for OVERFLOW;
                           signed field value or button mask for POINTER */
    uint32_t modifiers; /* enum astia_input_modifier mask */
    uint64_t sequence;  /* monotonic event counter */
};

#if defined(__cplusplus)
static_assert(sizeof(struct astia_input_event) == 24, "astia_input_event ABI changed");
#endif
