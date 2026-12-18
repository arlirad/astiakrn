add_library(arch_armv7 STATIC
        start.S
        vector.S
        usermode.S
        context.S
        cache.cpp
        context.cpp
        entropy.cpp
        freestanding.cpp
        generic_support.cpp
        gicv2.cpp
        mmu.cpp
        page_map.cpp
        pci_config.cpp
        pci_intx.cpp
        panic_format.cpp
        port.cpp
        signal.cpp
        syscall.cpp
        timer.cpp
)
target_include_directories(arch_armv7 PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

# The generic kernel has the full memory subsystem: the page map must take
# its table frames from the real allocator there, not the boot arena.
if (ASTIA_ARMV7_GENERIC)
    target_compile_definitions(arch_armv7 PUBLIC ASTIA_ARMV7_GENERIC=1)
endif ()
