# i686 PC compose.  The early-boot bring-up image is always available; the
# generic kernel graph (ASTIA_I686_GENERIC) links boot_i686_pc instead.
add_executable(astia_i686_bringup
        early_main.cpp
        arch/i686/irq.cpp
)

target_include_directories(astia_i686_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/i686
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

# The generic kernel graph's boot library: Multiboot1 handoff, init steps and
# the C++ entry that kmain.cpp provides.
if (ASTIA_I686_GENERIC)
    add_library(boot_i686_pc STATIC
            generic_init.cpp
            generic_irq.cpp
            multiboot.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../init.cpp
    )

    target_include_directories(boot_i686_pc PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${ASTIA_KERNEL_SOURCE_DIR}/include
    )

    target_link_libraries(boot_i686_pc PUBLIC arch_i686 plat_i686_pc)

    target_compile_options(boot_i686_pc PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
            $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
    )
else ()
    add_library(boot_i686_pc INTERFACE)
endif ()
