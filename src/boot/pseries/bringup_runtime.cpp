// Bring-up C++ runtime for the heap-less ppc64 image.
//
// astia_ppc64_bringup links no kernel heap (mm/new.cpp does that job in the
// generic kernel).  A polymorphic class's deleting destructor still
// references the global deallocation functions, so provide inert
// definitions: nothing in this stage deletes through them.
//
// These stubs live with the bring-up target on purpose.  While they sat in
// arch_ppc64's freestanding.cpp, every ppc64 image that links the arch
// library - the generic kernel included - resolved the global operator
// delete to the inert copy instead of the weak heap-backed one in
// mm/new.cpp, because these stubs are strong, which leaked every
// deallocation.
// This is the ppc32 #1120 bug.

#include <astia/common.hpp>

void operator delete(void*) noexcept {}

void operator delete[](void*) noexcept {}

void operator delete(void*, astia::usz) noexcept {}

void operator delete[](void*, astia::usz) noexcept {}
