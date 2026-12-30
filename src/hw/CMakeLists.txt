add_library(hw STATIC
        driver.cpp
        driver_sync.cpp
        mmio.cpp
        pci.cpp
        pci_ecam.cpp
        platform.cpp
        usb.cpp
        pci_msix.cpp
        pci_msi.cpp
)

# The platform bus interprets device trees through the shared FDT reader in
# src/boot.  The FDT handoff ports already compile it into their boot library,
# so hw must not carry a second copy there (both are whole-archived); the
# remaining ports get it from hw instead.
if (ARCH STREQUAL "x86_64" OR ARCH STREQUAL "i686" OR ARCH STREQUAL "mips" OR
        ARCH STREQUAL "mips64" OR ARCH STREQUAL "sparc")
    target_sources(hw PRIVATE ${ASTIA_KERNEL_SOURCE_DIR}/src/boot/fdt.cpp)
endif ()

target_include_directories(hw PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(hw PUBLIC libcore mm arch_${ARCH})
