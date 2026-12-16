# ARMv7-A bring-up stage.  The image is deliberately self-contained: it links
# the arch and platform libraries only, not the generic kernel graph.
add_executable(astia_armv7_bringup
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        early_main.cpp
        exception.cpp
        fdt.cpp
        irq.cpp
        runtime.cpp
        scheduler.cpp
        user.cpp
)

target_include_directories(astia_armv7_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/armv7-virt
)

target_link_libraries(astia_armv7_bringup PRIVATE arch_armv7 plat_armv7_virt libcore gcc)

target_compile_options(astia_armv7_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_armv7_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_armv7_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
