// Freestanding C++ runtime hooks for the ppc64 bring-up stage.
//
// The shared libcore_freestanding implementation pulls in <type_traits>,
// which the bare clang powerpc64 target has no C++ standard library for.
// This stage only needs the pure-virtual trap and the usual delete entry
// points; libcore still provides the mem* routines.

extern "C" void __cxa_pure_virtual() {
    while (true) {
        // A pure virtual call is a programming error: park the CPU.
        asm volatile("or 1,1,1");
    }
}

void operator delete(void* pointer) noexcept {
    (void) pointer;
}

void operator delete(void* pointer, unsigned long size) noexcept {
    (void) pointer;
    (void) size;
}

void operator delete[](void* pointer) noexcept {
    (void) pointer;
}

void operator delete[](void* pointer, unsigned long size) noexcept {
    (void) pointer;
    (void) size;
}
