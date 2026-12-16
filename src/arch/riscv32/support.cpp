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

extern "C" [[noreturn]] void __cxa_pure_virtual() {
    while (true) {
        __asm__ volatile("wfi");
    }
}
