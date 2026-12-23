# ARMv7 boot support for the Allwinner A10 (sun4i).
#
# boot_sun4i carries the pieces both images need (exception dispatch, handoff
# parsing, runtime stubs).  astia_sun4i_bringup is the self-contained early
# boot proof; the generic kernel adds generic_boot.cpp, boot_sun4i_init and the
# init steps behind ASTIA_SUN4I_GENERIC.
add_library(boot_sun4i STATIC
        ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../init.cpp
        arch/armv7/exception.cpp
        handoff.cpp
        runtime.cpp
)

if (ASTIA_SUN4I_GENERIC)
    target_sources(boot_sun4i PRIVATE generic_boot.cpp)
endif ()

# The LCD scanout is hardware-only: QEMU's cubieboard does not model the A10
# display engine, so the QEMU builds keep it off.
if (ASTIA_SUN4I_LCD)
    target_compile_definitions(boot_sun4i PUBLIC ASTIA_SUN4I_LCD=1)

    if (ASTIA_SUN4I_LCD_RAM)
        target_compile_definitions(boot_sun4i PUBLIC ASTIA_SUN4I_LCD_RAM=1)
    endif ()
endif ()

target_include_directories(boot_sun4i PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i
)

target_include_directories(boot_sun4i PRIVATE
        ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
)

target_link_libraries(boot_sun4i PUBLIC libcore)

# Generic-graph platform steps live apart from the bring-up image: the proof
# image must not pull the heap or page map in.
if (ASTIA_SUN4I_GENERIC)
    add_library(boot_sun4i_init STATIC
            generic_irq.cpp
            init_steps.cpp
    )

    target_include_directories(boot_sun4i_init PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/armv7
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/sun4i
    )

    target_link_libraries(boot_sun4i_init PUBLIC libcore)
endif ()

add_executable(astia_sun4i_bringup
        early_main.cpp
        arch/armv7/irq.cpp
)

target_include_directories(astia_sun4i_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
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
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
        "-Wl,--gc-sections"
        "-Wl,-z,max-page-size=4096"
)

set_target_properties(astia_sun4i_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)
