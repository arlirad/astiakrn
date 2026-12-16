# i686 PC bring-up stage.  The image is deliberately self-contained: it links
# the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_i686_bringup
        early_main.cpp
        irq.cpp
)

target_include_directories(astia_i686_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/i686
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/i686-pc
)

# `gcc` is the compiler runtime: 32-bit code needs its libgcc helpers for
# 64-bit arithmetic (src/CMakeLists clears the implicit link libraries).
target_link_libraries(astia_i686_bringup PRIVATE arch_i686 plat_i686_pc gcc)

target_compile_options(astia_i686_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_i686_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        # port-common.ld is INCLUDE()d by the per-arch script; the linker
        # resolves includes through its search path.
        "-Wl,-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
)

set_target_properties(astia_i686_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)

# The `boot` interface target keeps the generic composition uniform.
add_library(boot_i686_pc INTERFACE)
target_link_libraries(boot_i686_pc INTERFACE astia_i686_bringup)
