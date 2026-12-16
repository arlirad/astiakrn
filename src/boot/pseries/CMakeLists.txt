# ppc64 pseries bring-up stage.  The image is deliberately self-contained:
# it links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_ppc64_bringup
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        handoff.cpp
        fdt.cpp
        kmain.cpp
)

target_include_directories(astia_ppc64_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/pseries
)

target_link_libraries(astia_ppc64_bringup PRIVATE
        arch_ppc64
        plat_pseries
        libcore
)

target_link_options(astia_ppc64_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
)

set_target_properties(astia_ppc64_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
