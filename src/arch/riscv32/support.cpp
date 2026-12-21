#include <astia/common.hpp>

// Minimal freestanding C++ runtime helpers for the bring-up stage.
//
// The shared FDT visitor is an abstract base class, so its vtable references
// the pure-virtual handler, and its virtual destructor makes the compiler emit
// a deleting destructor even though the stage never deletes a visitor.  The
// inert deallocation stubs that satisfy those references live in the bring-up
// target (src/boot/virt/arch/riscv32/bringup_runtime.cpp), not here: the
// generic kernel links this library too and must resolve global operator
// delete to the heap-backed definition in mm/new.cpp.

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
