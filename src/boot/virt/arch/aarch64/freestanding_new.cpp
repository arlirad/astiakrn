#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

// The bring-up image has no heap library, but the shared FDT visitor is a
// polymorphic type and its vtable carries deleting destructors.  Nothing in
// this image allocates or deletes; halt if one of those paths is ever reached
// instead of pulling the whole heap into the self-test image.
void operator delete(void* value) noexcept {
    (void) value;
    astia::arch::cpu::halt();
}

void operator delete(void* value, astia::usz) noexcept {
    (void) value;
    astia::arch::cpu::halt();
}

void operator delete[](void* value) noexcept {
    (void) value;
    astia::arch::cpu::halt();
}

void operator delete[](void* value, astia::usz) noexcept {
    (void) value;
    astia::arch::cpu::halt();
}
