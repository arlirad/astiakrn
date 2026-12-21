add_library(plat_mips_malta STATIC
        malta_uart.cpp
)
target_include_directories(plat_mips_malta PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/mips
        ${ASTIA_KERNEL_SOURCE_DIR}/include)

# The generic kernel graph registers the FPGA UART as the process console and
# provides the inert 16550 platform hooks the shared driver expects.  The
# self-contained bring-up image keeps driving the UART directly and does not
# link either.
if (ASTIA_MIPS_GENERIC)
    target_sources(plat_mips_malta PRIVATE
            arch/mips/malta_console.cpp
            arch/mips/malta_intx.cpp
            malta_pic.cpp
            platform.cpp)
    target_include_directories(plat_mips_malta PUBLIC
            ${ASTIA_KERNEL_SOURCE_DIR}/src)
endif ()
