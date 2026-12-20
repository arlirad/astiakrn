add_library(plat_sun4i STATIC
        ccu.cpp
        display.cpp
        intc.cpp
        platform.cpp
        rtc.cpp
        timer.cpp
        uart.cpp
)

target_include_directories(plat_sun4i PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
