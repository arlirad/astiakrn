#pragma once

// Minimal freestanding <assert.h> for the bare-metal RISC-V 32-bit build:
// clang ships no target C library headers.  A failed assertion traps into the
// kernel's exception path, which reports the fault.

#ifndef NDEBUG
#define assert(expression) \
    (static_cast<bool>(expression) ? static_cast<void>(0) : __builtin_trap())
#else
#define assert(expression) static_cast<void>(0)
#endif
