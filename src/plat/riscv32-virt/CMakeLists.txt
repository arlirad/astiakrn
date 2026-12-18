# The RISC-V 32-bit virt platform layer publishes the fixed board addresses
# and the inert platform hooks the generic drivers reference.
add_library(plat_riscv32_virt STATIC
        platform.cpp
)

target_include_directories(plat_riscv32_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
