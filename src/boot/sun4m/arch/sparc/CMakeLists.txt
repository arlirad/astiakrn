# Shared SPARC sun4m early-boot pieces: the romvec handoff parser, the stage
# console and the boot-CPU trap/IRQ dispatch.  The bring-up stage and the
# generic-kernel boot layer both link them.
add_library(sparc_sun4m_stage STATIC
        console.cpp
        exception.cpp
        handoff.cpp
        irq.cpp
)

target_include_directories(sparc_sun4m_stage PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc
)

target_link_libraries(sparc_sun4m_stage PUBLIC arch_sparc plat_sparc_sun4m libcore)

# SPARC V8 bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_sparc_bringup
        early_main.cpp
)

target_include_directories(astia_sparc_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc
)

target_link_libraries(astia_sparc_bringup PRIVATE sparc_sun4m_stage)

target_compile_options(astia_sparc_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

if (ARCH STREQUAL "sparc")
    # The SPARC toolchain invokes GNU ld directly; -Wl is only for compiler
    # driver link commands.
    set(_astia_sparc_symbol_search_path "-L${ASTIA_KERNEL_SYMBOLS_DIR}")
else ()
    set(_astia_sparc_symbol_search_path "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}")
endif ()

target_link_options(astia_sparc_bringup PRIVATE
        ${_astia_sparc_symbol_search_path}
        "-T${ASTIA_LINKER_SCRIPT}"
        "--gc-sections"
)

set_target_properties(astia_sparc_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)

# Generic-kernel boot layer.  The romvec handoff becomes the generic boot
# info, the SRMMU identity map is activated, the ESCC console is registered,
# and kmain_entry runs the init plan.  The trap/IRQ path is still the stage
# dispatcher: the generic interrupt router is a later milestone.
add_library(boot_sparc_sun4m STATIC
        generic_boot.cpp
        boot_handoff.cpp
        early_boot.cpp
        init_steps.cpp
        smp.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../init.cpp
)

target_include_directories(boot_sparc_sun4m PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4m/arch/sparc
)

target_link_libraries(boot_sparc_sun4m PUBLIC sparc_sun4m_stage)
