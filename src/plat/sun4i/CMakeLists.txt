add_library(plat_sun4i STATIC
        intc.cpp
        timer.cpp
        uart.cpp
)

target_include_directories(plat_sun4i PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
