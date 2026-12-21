#include <astia/common.hpp>

// The ppc32 bring-up image links no kernel heap (mm/new.cpp does that job in
// the generic kernel).  A polymorphic class's deleting destructor still
// references the global deallocation functions, so provide inert
// definitions: nothing in the stage deletes through them.
//
// These stubs live with the bring-up target on purpose.  While they sat in
// arch_ppc's runtime.cpp, every ppc32 image that links the arch library - the
// generic kernel included - resolved the global operator delete to the inert
// copy instead of the heap-backed one in mm/new.cpp (both are weak, so link
// order decided), which leaked every deallocation.
void operator delete(void*) noexcept {}

void operator delete[](void*) noexcept {}

void operator delete(void*, astia::usz) noexcept {}

void operator delete[](void*, astia::usz) noexcept {}
