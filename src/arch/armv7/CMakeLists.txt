add_library(arch_armv7 STATIC
        start.S
        vector.S
        usermode.S
        context.S
        context.cpp
        freestanding.cpp
        generic_support.cpp
        gicv2.cpp
        mmu.cpp
        panic_format.cpp
        port.cpp
        signal.cpp
        timer.cpp
)
target_include_directories(arch_armv7 PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
