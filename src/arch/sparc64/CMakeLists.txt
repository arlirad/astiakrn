if (ARCH STREQUAL "sparc64")
    add_library(arch_sparc64 STATIC
            start.S
            traps.S
            serial.cpp
            mmu.cpp
            timer.cpp
            trap_dispatch.cpp
    )

    target_include_directories(arch_sparc64 PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4u/arch/sparc64)
endif ()
