// Freestanding C++ runtime hooks for the ppc64 port.
//
// libcore_freestanding provides the strong pure-virtual trap in the generic
// kernel; the bring-up image has no such library, hence the weak fallback.
// The matching delete operators are kept here explicit.

extern "C" __attribute__((weak)) void __cxa_pure_virtual() {
    while (true) {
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
