#pragma once

#include <stdint.h>

/*
 * astia/api/input.h - userspace input events for /dev/input/eventN.
 *
 * A key event carries the logical key identity used by the kernel input core
 * (<astia/input/key.hpp>), the press/release edge and the aggregate modifier
 * state after the edge.  The event stream is a fixed-width record array;
 * read() returns whole records.
 */

#define ASTIA_INPUT_ABI_VERSION 1

enum astia_input_event_type {
    ASTIA_INPUT_KEY      = 1,
    ASTIA_INPUT_OVERFLOW = 2,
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

struct astia_input_event {
    uint32_t type;      /* enum astia_input_event_type */
    uint32_t code;      /* astia::input::key value for ASTIA_INPUT_KEY */
    uint32_t value;     /* 1 press, 0 release; dropped count for OVERFLOW */
    uint32_t modifiers; /* enum astia_input_modifier mask */
    uint64_t sequence;  /* monotonic event counter */
};

#if defined(__cplusplus)
static_assert(sizeof(struct astia_input_event) == 24, "astia_input_event ABI changed");
#endif
