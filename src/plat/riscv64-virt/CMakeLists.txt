# The RISC-V virt platform layer only publishes the fixed board addresses;
# the shared hardware drivers live under src/hw/.
add_library(plat_riscv64_virt INTERFACE)

target_include_directories(plat_riscv64_virt INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
