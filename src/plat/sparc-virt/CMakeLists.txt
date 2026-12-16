add_library(plat_sparc_virt STATIC
        escc.cpp
        intc.cpp
        power.cpp
        timer.cpp
)

target_include_directories(plat_sparc_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
