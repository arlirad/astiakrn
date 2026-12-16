add_library(plat_mips_malta STATIC
        malta_uart.cpp
)
target_include_directories(plat_mips_malta PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
