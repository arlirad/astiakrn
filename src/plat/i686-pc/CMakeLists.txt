add_library(plat_i686_pc STATIC
        serial.cpp
)

target_include_directories(plat_i686_pc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
