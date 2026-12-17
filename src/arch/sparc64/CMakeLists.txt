if (ARCH STREQUAL "sparc64")
    add_library(arch_sparc64 STATIC
            start.S
            traps.S
            serial.cpp
            mmu.cpp
            timer.cpp
            trap_dispatch.cpp
    )

    if (ASTIA_SPARC64_GENERIC)
        target_sources(arch_sparc64 PRIVATE port.cpp page_map.cpp platform_support.cpp interrupts.cpp)
    endif ()

    target_include_directories(arch_sparc64 PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sparc64-sun4u)
endif ()
