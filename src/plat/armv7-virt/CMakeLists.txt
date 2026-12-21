add_library(plat_armv7_virt STATIC
        pl011.cpp
        platform.cpp
        arch/armv7/psci.cpp
        arch/armv7/timer_source.cpp
)

target_include_directories(plat_armv7_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/armv7
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
