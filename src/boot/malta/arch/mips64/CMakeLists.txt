# Boot glue for the generic MIPS64 kernel graph.  The handoff/init steps are
# filled in milestone by milestone; the bring-up image below stays
# self-contained and does not use this library.
# Shared exception/IRQ glue, linked by both the bring-up image and the
# generic kernel.
add_library(boot_malta_common STATIC
        exception.cpp
        irq.cpp
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/init.cpp
)
target_include_directories(boot_malta_common PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/malta/arch/mips64
)
target_link_libraries(boot_malta_common PUBLIC arch_mips64 plat_malta)

# Generic-kernel entry: builds boot_info from the Malta prom table and calls
# kmain_entry.
add_library(boot_malta STATIC
        boot.cpp
        init_steps.cpp
)
target_include_directories(boot_malta PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src
)
target_link_libraries(boot_malta PUBLIC boot_malta_common)

# Malta MIPS64 bring-up stage.  The image is deliberately self-contained: it
# links the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_mips64_bringup
        early_main.cpp
        # The generic graph gets these from libcore; the self-contained
        # bring-up image links only this minimal copy.
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips64/support.cpp
)

target_include_directories(astia_mips64_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips64
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/malta/arch/mips64
)

target_link_libraries(astia_mips64_bringup PRIVATE boot_malta_common)

target_compile_options(astia_mips64_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_mips64_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_mips64_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
