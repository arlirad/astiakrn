# The ppce500 console is the shared NS16550 driver in include/astia/hw; this
# platform library carries the board constants and the MMIO port-I/O bus that
# drivers reach through the generic dev::pio_bus callbacks.
add_library(plat_ppc_e500 STATIC
        platform.cpp
)

target_include_directories(plat_ppc_e500 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
