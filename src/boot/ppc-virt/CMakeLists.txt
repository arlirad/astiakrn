# The ppc bring-up image is deliberately self-contained: arch, platform
# constants, and the shared FDT core only.
add_executable(astia_ppc_bringup
        early_main.cpp
        fdt.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
)

target_include_directories(astia_ppc_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/ppc
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/ppc-e500
)

target_link_libraries(astia_ppc_bringup PRIVATE arch_ppc plat_ppc_e500 libcore)

target_compile_options(astia_ppc_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_ppc_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-Wl,--gc-sections"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
)

set_target_properties(astia_ppc_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
