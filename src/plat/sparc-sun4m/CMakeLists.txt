add_library(plat_sparc_sun4m STATIC
        arch/sparc/escc.cpp
        arch/sparc/intc.cpp
        lance.cpp
        arch/sparc/power.cpp
        arch/sparc/timer.cpp
)

target_include_directories(plat_sparc_sun4m PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/sparc
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
