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
        # traps.S installs the ta syscall entry only where its C door exists
        # (context.cpp below); the bring-up image never enters user mode.
        target_compile_definitions(arch_sparc64 PRIVATE ASTIA_SPARC64_GENERIC=1)

        target_sources(arch_sparc64 PRIVATE
                context.S
                context.cpp
                interrupts.cpp
                pci_intx.cpp
                page_map.cpp
                platform_support.cpp
                port.cpp
                signal.cpp)
    endif ()

    target_include_directories(arch_sparc64 PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4u/arch/sparc64)
endif ()
