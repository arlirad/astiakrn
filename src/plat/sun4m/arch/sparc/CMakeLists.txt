add_library(plat_sparc_sun4m STATIC
        escc.cpp
        intc.cpp
        lance.cpp
        power.cpp
        timer.cpp
)

target_include_directories(plat_sparc_sun4m PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
