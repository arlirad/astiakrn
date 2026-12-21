add_library(plat_sun4i STATIC
        ccu.cpp
        display.cpp
        intc.cpp
        platform.cpp
        timer.cpp
        uart.cpp
        usb.cpp
)

if (ASTIA_SUN4I_USB)
    target_compile_definitions(plat_sun4i PUBLIC ASTIA_SUN4I_USB=1)
endif ()

target_include_directories(plat_sun4i PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
