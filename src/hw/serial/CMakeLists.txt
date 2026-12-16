add_library(hw_serial STATIC
        pl011.cpp
)

target_include_directories(hw_serial PUBLIC
        ${ASTIA_KERNEL_SOURCE_DIR}/src/hw
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(hw_serial PUBLIC libcore)
