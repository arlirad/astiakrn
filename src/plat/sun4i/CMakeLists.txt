add_library(plat_sun4i STATIC
        arch/armv7/axp209.cpp
        arch/armv7/ccu.cpp
        arch/armv7/display.cpp
        arch/armv7/intc.cpp
        platform.cpp
        rtc.cpp
        arch/armv7/timer.cpp
        arch/armv7/usb.cpp
        arch/armv7/sun4i_mmc.cpp
        uart.cpp
        panel.cpp
)

if (ASTIA_SUN4I_USB)
    target_compile_definitions(plat_sun4i PUBLIC ASTIA_SUN4I_USB=1)
endif ()

# Hardware-only: the tablet's U-Boot leaves the LCD scanning out, so the
# kernel can keep the loader's TCON/DE setup instead of reprogramming it.
if (ASTIA_SUN4I_LCD_ADOPT)
    target_compile_definitions(plat_sun4i PUBLIC ASTIA_SUN4I_LCD_ADOPT=1)
endif ()

target_include_directories(plat_sun4i PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
