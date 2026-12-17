add_library(plat_malta STATIC
        uart_platform.cpp
)

target_include_directories(plat_malta PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
