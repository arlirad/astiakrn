# ARMv7 boot support for the Allwinner A10 (sun4i).
#
# boot_sun4i carries the pieces the generic kernel image will need (exception
# dispatch, INTC IRQ routing).  astia_sun4i_bringup is the self-contained
# early-boot proof image.
add_library(boot_sun4i STATIC
        exception.cpp
        irq.cpp
)

target_include_directories(boot_sun4i PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i
)

target_include_directories(boot_sun4i PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
)

target_link_libraries(boot_sun4i PUBLIC libcore)

add_executable(astia_sun4i_bringup
        early_main.cpp
)

target_include_directories(astia_sun4i_bringup PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i
)

target_link_libraries(astia_sun4i_bringup PRIVATE
        arch_armv7 boot_sun4i gcc plat_sun4i)

target_compile_options(astia_sun4i_bringup PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:-ffunction-sections>
        $<$<COMPILE_LANGUAGE:CXX>:-fdata-sections>
)

target_link_options(astia_sun4i_bringup PRIVATE
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_sun4i_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
