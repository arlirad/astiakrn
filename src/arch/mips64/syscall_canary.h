#pragma once

// Shared between vectors.S (which paints the exception frame before saving
// registers) and exception.cpp (which verifies the frame afterwards) when
// ASTIA_MIPS64_SYSCALL_CANARY is enabled.  The pattern is arbitrary but
// distinctive: a genuinely saved register equal to it would be a coincidence.
#define ASTIA_MIPS64_CANARY_PATTERN 0xdeadbeefcafef00d

// 64-bit words of the exception frame owned by the unconditional save
// sequence: the GPR area through the CP0 UserLocal and $gp slots.  The CP1
// tail is saved only when the CPU has an FPU, so it is deliberately outside
// the painted range.
#define ASTIA_MIPS64_CANARY_WORDS 35
