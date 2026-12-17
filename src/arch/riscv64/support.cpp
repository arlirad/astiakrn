#include <astia/common.hpp>

// Minimal freestanding C++ runtime helpers for the bring-up stage.
//
// The shared FDT visitor has a virtual destructor, so the compiler emits a
// deleting destructor even though the stage never deletes a visitor.  The
// full implementation lives in libcore_freestanding, which this image does
// not link.
void operator delete(void* pointer) noexcept {
    (void) pointer;
}

void operator delete(void* pointer, astia::usz size) noexcept {
    (void) pointer;
    (void) size;
}

// Referenced by the vtable of a class with pure virtual members.  A pure
// virtual call is a fatal kernel bug; the bring-up stage parks.
extern "C" void __cxa_pure_virtual() {
    while (true) {
        __asm__ volatile("wfi");
    }
}
