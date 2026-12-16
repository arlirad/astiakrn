add_library(plat_riscv64_virt STATIC
        ns16550.cpp
)

target_include_directories(plat_riscv64_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
