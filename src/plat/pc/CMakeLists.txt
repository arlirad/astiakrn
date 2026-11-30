# Generic x86-64 PC platform.
#
# A PC exposes ACPI through the RSDP the loader hands over (UEFI
# configuration table, Multiboot2 or PVH), so there is no firmware blob to
# read here.  The library exists to keep the platform layer uniform: the
# kernel links plat_${PLATFORM} for every target.

add_library(plat_pc STATIC
        acpi_tables.cpp
)

target_include_directories(plat_pc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)

target_link_libraries(plat_pc PUBLIC libcore)
