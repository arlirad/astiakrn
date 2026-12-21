#include <astia/common.hpp>

// The bring-up image links no kernel heap (mm/new.cpp does that job in the
// full kernel).  A polymorphic class's deleting destructor still references
// the global deallocation functions, so provide inert definitions: nothing in
// the stage deletes through them.
void operator delete(void*) noexcept {}

void operator delete[](void*) noexcept {}

void operator delete(void*, astia::usz) noexcept {}

void operator delete[](void*, astia::usz) noexcept {}

// A pure virtual call in the stage has no recovery path.
extern "C" [[noreturn]] __attribute__((weak)) void __cxa_pure_virtual() {
    while (true) {
        __asm__ volatile("wfi");
    }
}
