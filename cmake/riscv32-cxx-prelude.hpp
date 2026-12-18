#pragma once

// Force-included prelude for the freestanding RISC-V 32-bit kernel build.
//
// clang's bare-metal driver has no target C library headers, but libc++'s
// C++ headers reference the global C names (for example `using ::memcpy` in
// <cstring>).  The kernel implements these symbols itself
// (src/lib/memory.cpp); declare them here so the C++ headers resolve.
//
// The kernel is single-threaded and freestanding: libc++ has no thread API
// for this target, so select its no-threads configuration.

#define _LIBCPP_HAS_NO_THREADS 1

// The ABI tag exists to catch ODR violations between libc++ configurations;
// the kernel is a single static image, and the tag conflicts with the
// placement-new declarations the kernel headers make at global scope.
#define _LIBCPP_NO_ABI_TAG 1

extern "C" {
void* memcpy(void* destination, const void* source, __SIZE_TYPE__ count);
void* memmove(void* destination, const void* source, __SIZE_TYPE__ count);
void* memset(void* destination, int value, __SIZE_TYPE__ count);
int   memcmp(const void* first, const void* second, __SIZE_TYPE__ count);
}
