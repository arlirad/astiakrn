#include <astia/common.hpp>

// Minimal freestanding C++ runtime helpers for the bring-up stage.
//
// The shared FDT visitor is an abstract base class, so its vtable references
// the pure-virtual handler, and its virtual destructor makes the compiler emit
// a deleting destructor even though the stage never deletes a visitor.  The
// full implementations live in libcore_freestanding, which this image does not
// link.
void operator delete(void* pointer) noexcept {
    (void) pointer;
}

void operator delete(void* pointer, astia::usz size) noexcept {
    (void) pointer;
    (void) size;
}

// Weak fallback for the bring-up image, which does not link
// libcore_freestanding: a class with pure virtual members references this.
// The full definition in libcore_freestanding wins in the generic kernel.
extern "C" __attribute__((weak)) void __cxa_pure_virtual() {
    while (true) {
        __asm__ volatile("wfi");
    }
}

// Static C++ objects with destructors register through atexit; the bring-up
// image has no userspace teardown to run them.
extern "C" __attribute__((weak)) int atexit(void (*function)(void)) {
    (void) function;

    return 0;
}
