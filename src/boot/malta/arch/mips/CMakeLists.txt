# MIPS32 Malta bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_mips_bringup
        early_main.cpp
        exception.cpp
)

target_include_directories(astia_mips_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/malta/arch/mips
)

target_link_libraries(astia_mips_bringup PRIVATE arch_mips plat_mips_malta)

target_compile_options(astia_mips_bringup PRIVATE
        -ffunction-sections
        -fdata-sections
)

target_link_options(astia_mips_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-Wl,--gc-sections"
        "-Wl,-u,__mips_exception_vector"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
)

set_target_properties(astia_mips_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)

# Generic kernel graph entry.  start.S enters astia_mips_early_main with the
# Malta/YAMON handoff; this library parses it, builds the boot info, registers
# the port init steps, and calls kmain_entry.
if (ASTIA_MIPS_GENERIC)
    add_library(boot_mips_malta STATIC
            generic_boot.cpp
            init_steps.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../init.cpp
    )

    target_include_directories(boot_mips_malta PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/malta/arch/mips
    )

    target_include_directories(boot_mips_malta PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips
    )

    target_link_libraries(boot_mips_malta PUBLIC libcore hw_serial)
endif ()
