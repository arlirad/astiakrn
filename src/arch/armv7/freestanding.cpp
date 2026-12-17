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

/* libgcc's helper members reference a few C library entry points that the
   freestanding kernel image does not carry.  Nothing calls them on a working
   path: they are the failure and TLS-emulation edges of the runtime. */
[[noreturn]] __attribute__((weak)) void abort() {
    while (true) {
        __asm__ volatile("wfi");
    }
}

__attribute__((weak)) int fflush(void*) {
    return 0;
}

__attribute__((weak)) int fprintf(void*, const char*, ...) {
    return -1;
}

__attribute__((weak)) void* _impure_ptr = nullptr;

__attribute__((weak)) void* malloc(astia::usz) {
    // No general-purpose allocator in the kernel image: callers must use the
    // typed heap.  A null result is the honest answer.
    return nullptr;
}
}
