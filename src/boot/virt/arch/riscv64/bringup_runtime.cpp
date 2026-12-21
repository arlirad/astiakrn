#include <astia/common.hpp>

// The riscv64 bring-up image links no kernel heap (mm/new.cpp does that job
// in the generic kernel).  A polymorphic class's deleting destructor still
// references the global deallocation functions, so provide inert
// definitions: nothing in the stage deletes through them.
//
// These stubs live with the bring-up target on purpose.  While they sat in
// arch_riscv64's support.cpp, every riscv64 image that links the arch library
// - the generic kernel included - resolved the global operator delete to the
// inert copy instead of the heap-backed one in mm/new.cpp (a strong stub wins
// over the weak heap definition regardless of link order), which dropped
// every deallocation.
void operator delete(void* pointer) noexcept {
    (void) pointer;
}

void operator delete(void* pointer, astia::usz size) noexcept {
    (void) pointer;
    (void) size;
}
