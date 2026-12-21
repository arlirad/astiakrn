// Freestanding C++ runtime hooks for the ppc64 port.
//
// libcore_freestanding provides the strong pure-virtual trap in the generic
// kernel; the bring-up image has no such library, hence the weak fallback.
//
// The global operator delete definitions deliberately live with the image
// that needs them: the heap-less bring-up target compiles
// bringup_runtime.cpp, while every image that links the kernel heap resolves
// them to mm/new.cpp.  Strong inert stubs here would win by link order and
// silently drop every deallocation in the generic kernel (the ppc32 #1120
// bug).

extern "C" __attribute__((weak)) void __cxa_pure_virtual() {
    while (true) {
        asm volatile("or 1,1,1");
    }
}
