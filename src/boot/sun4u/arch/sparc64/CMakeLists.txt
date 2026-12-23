if (ASTIA_SPARC64_GENERIC)
    # Generic kernel boot handoff: enters kmain_entry with the boot
    # information the generic graph expects.
    add_library(boot_sparc64_sun4u STATIC
            console.cpp
            generic_main.cpp
            init_steps.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../init.cpp
            ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
    )

    target_include_directories(boot_sparc64_sun4u PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc64
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4u/arch/sparc64
    )

    target_link_libraries(boot_sparc64_sun4u PUBLIC libcore)
else ()
    add_executable(astia_sparc64_bringup
            early_main.cpp
    )

    target_include_directories(astia_sparc64_bringup PRIVATE
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/sparc64
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4u/arch/sparc64
    )

    target_link_libraries(astia_sparc64_bringup PRIVATE
            arch_sparc64
            plat_sparc64_sun4u
            libcore
    )

    target_link_options(astia_sparc64_bringup PRIVATE
            "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
            "-T${ASTIA_LINKER_SCRIPT}"
            "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
            "-Wl,-z,max-page-size=0x2000"
    )

    set_target_properties(astia_sparc64_bringup PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
            LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
    )
endif ()
