# The shared NS16550 console is header-only (<astia/hw/uart16550.hpp>), so
# this platform library only carries the generic PC firmware accessors.
add_library(plat_i686_pc STATIC
        # The PC platform has no flat firmware table blob: ACPI is walked from
        # the RSDP.  The generic PC accessor reports "absent" for both entry
        # points; sharing the file keeps one implementation for every PC.
        ../x86_64/acpi_tables.cpp
)

target_include_directories(plat_i686_pc PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${ASTIA_KERNEL_SOURCE_DIR}/include
)
