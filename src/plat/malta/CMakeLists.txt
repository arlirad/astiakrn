add_library(plat_malta STATIC
        arch/mips64/uart_platform.cpp
)

target_include_directories(plat_malta PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/mips64
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
