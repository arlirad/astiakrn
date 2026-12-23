# pseries boot support.
#
# boot_pseries carries the pieces the generic kernel image needs (generic
# entry, boot-info handoff, init steps, FDT interpretation).  The
# astia_ppc64_bringup image is the self-contained early-boot proof.
add_library(boot_pseries STATIC
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/init.cpp
        handoff.cpp
        fdt.cpp
)

target_include_directories(boot_pseries PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/pseries
)

target_include_directories(boot_pseries PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc64
)

target_link_libraries(boot_pseries PUBLIC libcore)

option(ASTIA_PPC64_SPAWN_SMOKE
        "Build the concurrent spawn-loop smoke init step into the pseries kernel" OFF)

if (ASTIA_PPC64_SPAWN_SMOKE)
    # Test-only: the step spawns workers concurrently and checks context
    # identity and stack canaries.  Compiled out of production images.
    target_compile_definitions(boot_pseries PRIVATE ASTIA_PPC64_SPAWN_SMOKE=1)
endif ()

if (ASTIA_PPC64_GENERIC)
    target_sources(boot_pseries PRIVATE
            generic_boot.cpp
            boot_handoff.cpp
            init_steps.cpp
    )

    target_compile_definitions(boot_pseries PUBLIC ASTIA_PPC64_GENERIC=1)
    target_link_libraries(boot_pseries PUBLIC arch_ppc64 plat_pseries)
endif ()

add_executable(astia_ppc64_bringup
        kmain.cpp
        bringup_runtime.cpp
)

target_include_directories(astia_ppc64_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/pseries
)

target_link_libraries(astia_ppc64_bringup PRIVATE
        arch_ppc64
        boot_pseries
        plat_pseries
        libcore
)

target_link_options(astia_ppc64_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
)

set_target_properties(astia_ppc64_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
