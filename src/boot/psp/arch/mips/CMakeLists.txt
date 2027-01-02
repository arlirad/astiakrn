# PSP bring-up image: banner on the framebuffer and Uart4, five system timer
# ticks through the interrupt controller, and a syscall probe. It links only
# the platform library, not the generic kernel graph.
add_executable(astia_psp_bringup
        start.S
        vectors.S
        early_main.cpp
        exception.cpp
)

target_include_directories(astia_psp_bringup PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

# arch_mips only contributes the weak memset/memcpy and 64-bit division
# helpers from support.cpp here.
target_link_libraries(astia_psp_bringup PRIVATE plat_mips_psp arch_mips)

target_compile_options(astia_psp_bringup PRIVATE
        -ffunction-sections
        -fdata-sections
)

target_link_options(astia_psp_bringup PRIVATE
        "-Wl,-L${ASTIA_KERNEL_SYMBOLS_DIR}"
        "-T${ASTIA_LINKER_SCRIPT}"
        "-Wl,--gc-sections"
        "-Wl,-u,__psp_exception_vector"
        "-L${ASTIA_KERNEL_SOURCE_DIR}/cmake/linker"
)

set_target_properties(astia_psp_bringup PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/src"
        LINK_DEPENDS "${ASTIA_LINKER_SCRIPT}"
)

# Reject MIPS32-only encodings, then wrap the image in IPL blocks
# (astia_psp_bringup.kbooti) for jpcsp's --reboot path or a Pandora stick.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_custom_command(TARGET astia_psp_bringup POST_BUILD
        COMMAND ${Python3_EXECUTABLE} ${ASTIA_KERNEL_SOURCE_DIR}/scripts/psp/check-allegrex-isa.py
                $<TARGET_FILE:astia_psp_bringup>
        COMMAND ${Python3_EXECUTABLE} ${ASTIA_KERNEL_SOURCE_DIR}/scripts/psp/mkkbooti.py
                $<TARGET_FILE:astia_psp_bringup> $<TARGET_FILE:astia_psp_bringup>.kbooti
        VERBATIM)

# Generic kernel graph entry: src/arch/mips/start.S enters
# astia_mips_early_main, which fixes the memory layout, registers the PSP init
# steps and calls kmain_entry.
if (ASTIA_MIPS_GENERIC)
    add_library(boot_mips_psp STATIC
            generic_boot.cpp
            init_steps.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../init.cpp
    )

    target_include_directories(boot_mips_psp PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/include
            ${ASTIA_KERNEL_SOURCE_DIR}/src/dev
            ${ASTIA_KERNEL_SOURCE_DIR}/src/plat/psp/arch/mips
    )

    target_include_directories(boot_mips_psp PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${ASTIA_KERNEL_SOURCE_DIR}/src/arch/mips
    )

    target_link_libraries(boot_mips_psp PUBLIC libcore hw_serial)
endif ()
