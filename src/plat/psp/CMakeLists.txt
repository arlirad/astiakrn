# Sony PSP platform. Board constants, console and interrupt glue live under
# arch/<arch>/, as for malta.
if (ARCH STREQUAL "mips")
    add_subdirectory(arch/mips)
else ()
    message(FATAL_ERROR "No psp platform port for ARCH=${ARCH}")
endif ()
