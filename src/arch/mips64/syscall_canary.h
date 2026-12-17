#pragma once

// Shared between vectors.S (which paints the exception frame before saving
// registers) and exception.cpp (which verifies the frame afterwards) when
// ASTIA_MIPS64_SYSCALL_CANARY is enabled.  The pattern is arbitrary but
// distinctive: a genuinely saved register equal to it would be a coincidence.
#define ASTIA_MIPS64_CANARY_PATTERN 0xdeadbeefcafef00d

// 64-bit words of the exception frame owned by the save sequence: the whole
// frame except the trailing pad word (FRAME_SIZE / 8 - 1).
#define ASTIA_MIPS64_CANARY_WORDS 33
