add_library(plat_i686_pc INTERFACE)

target_include_directories(plat_i686_pc INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
