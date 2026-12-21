add_library(plat_sun4i STATIC
        arch/armv7/ccu.cpp
        arch/armv7/display.cpp
        arch/armv7/intc.cpp
        platform.cpp
        rtc.cpp
        arch/armv7/timer.cpp
        uart.cpp
        panel.cpp
)

target_include_directories(plat_sun4i PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
