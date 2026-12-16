// ARM EABI runtime entry points the compiler may call for structure copies
// and zero-initialization.  They normally live in newlib or libgcc; the
// freestanding kernel provides them through the shared memory routines.
#include <astia/common.hpp>

extern "C" {
void* memset(void* destination, int value, astia::usz count);
void* memcpy(void* destination, const void* source, astia::usz count);
void* memmove(void* destination, const void* source, astia::usz count);

void __aeabi_memclr(void* destination, astia::usz count) {
    memset(destination, 0, count);
}

void __aeabi_memclr4(void* destination, astia::usz count) {
    memset(destination, 0, count);
}

void __aeabi_memclr8(void* destination, astia::usz count) {
    memset(destination, 0, count);
}

void __aeabi_memset(void* destination, astia::usz count, int value) {
    memset(destination, value, count);
}

void __aeabi_memset4(void* destination, astia::usz count, int value) {
    memset(destination, value, count);
}

void __aeabi_memset8(void* destination, astia::usz count, int value) {
    memset(destination, value, count);
}

void __aeabi_memcpy(void* destination, const void* source, astia::usz count) {
    memcpy(destination, source, count);
}

void __aeabi_memcpy4(void* destination, const void* source, astia::usz count) {
    memcpy(destination, source, count);
}

void __aeabi_memcpy8(void* destination, const void* source, astia::usz count) {
    memcpy(destination, source, count);
}

void __aeabi_memmove(void* destination, const void* source, astia::usz count) {
    memmove(destination, source, count);
}

void __aeabi_memmove4(void* destination, const void* source, astia::usz count) {
    memmove(destination, source, count);
}

void __aeabi_memmove8(void* destination, const void* source, astia::usz count) {
    memmove(destination, source, count);
}
}
