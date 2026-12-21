add_library(arch_sparc STATIC
        start.S
        trap.S
        window.S
        mmu.cpp
)

target_include_directories(arch_sparc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

# The generic kernel graph needs the full architecture contract.  The
# early-boot stage only uses start/trap/window/mmu, so the rest is built when
# ASTIA_SPARC_GENERIC is selected (the option is declared in src/CMakeLists.txt
# after this directory; a -D value is a cache entry visible here already).
if (ASTIA_SPARC_GENERIC)
    target_include_directories(arch_sparc PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc
            ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
    )

    target_sources(arch_sparc PRIVATE
            context.S
            port.cpp
            timer_source.cpp
            page_map.cpp
            generic_support.cpp
            entropy.cpp
            io.cpp
            pci_config.cpp
            runtime.cpp
            v9_compat.cpp
    )
endif ()
