add_library(plat_armv7_virt STATIC
        pl011.cpp
        platform.cpp
        psci.cpp
)

target_include_directories(plat_armv7_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
