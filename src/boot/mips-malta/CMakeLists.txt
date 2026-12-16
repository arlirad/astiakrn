# MIPS32 Malta bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_mips_bringup
        early_main.cpp
        exception.cpp
)

target_include_directories(astia_mips_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/mips-malta
)

target_link_libraries(astia_mips_bringup PRIVATE arch_mips plat_mips_malta)

target_compile_options(astia_mips_bringup PRIVATE
        -ffunction-sections
        -fdata-sections
)

target_link_options(astia_mips_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-Wl,--gc-sections"
        "-Wl,-u,__mips_exception_vector"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
)

set_target_properties(astia_mips_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
