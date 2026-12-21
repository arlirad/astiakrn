# The ppce500 console is the shared NS16550 driver in include/astia/hw; this
# platform library carries the board constants and the MMIO port-I/O bus that
# drivers reach through the generic dev::pio_bus callbacks.  The e500 platform
# glue programs the PowerPC MPIC, PCI host bridge and TLB, so it lives under
# arch/ppc.
add_library(plat_ppc_e500 STATIC
        arch/ppc/platform.cpp
)

target_include_directories(plat_ppc_e500 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/arch/ppc
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
