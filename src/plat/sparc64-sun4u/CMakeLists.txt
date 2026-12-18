add_library(plat_sparc64_sun4u STATIC
        platform.cpp
)

target_include_directories(plat_sparc64_sun4u PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR})
