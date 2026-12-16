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
