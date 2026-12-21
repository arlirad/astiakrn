# The RISC-V virt platform layer publishes the fixed board addresses and the
# inert platform hooks the generic drivers reference.  The PLIC hook is
# riscv64 architecture glue and lives under arch/riscv64.
add_library(plat_riscv64_virt STATIC
        arch/riscv64/platform.cpp
)

target_include_directories(plat_riscv64_virt PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/riscv64
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
