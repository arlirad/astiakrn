# The ppce500 console is the shared NS16550 driver in include/astia/hw;
# this platform library only carries the board constants.
add_library(plat_ppc_e500 INTERFACE)

target_include_directories(plat_ppc_e500 INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include)
