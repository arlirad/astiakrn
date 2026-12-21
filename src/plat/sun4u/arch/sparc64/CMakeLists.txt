add_library(plat_sparc64_sun4u INTERFACE)

target_include_directories(plat_sparc64_sun4u INTERFACE
        ${ASTIA_KERNEL_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR})
