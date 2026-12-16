# The NS16550 console is header-only in the shared hw headers, so the Malta
# platform layer only carries addresses and board constants.
add_library(plat_malta INTERFACE)

target_include_directories(plat_malta INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
