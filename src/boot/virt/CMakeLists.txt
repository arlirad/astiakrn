# The `virt` boot tree is shared by every QEMU virt port.  The root carries no
# sources of its own: each architecture keeps its boot entries, handoff and
# stage glue under arch/<arch>/.
if (ARCH STREQUAL "x86_64")
    add_subdirectory(arch/x86_64)
elseif (ARCH STREQUAL "aarch64")
    add_subdirectory(arch/aarch64)
elseif (ARCH STREQUAL "armv7")
    add_subdirectory(arch/armv7)
elseif (ARCH STREQUAL "ppc")
    add_subdirectory(arch/ppc)
elseif (ARCH STREQUAL "riscv32")
    add_subdirectory(arch/riscv32)
elseif (ARCH STREQUAL "riscv64")
    add_subdirectory(arch/riscv64)
else ()
    message(FATAL_ERROR "No virt boot port for ARCH=${ARCH}")
endif ()
