# Sony PSP boot tree; the bring-up image lives under arch/<arch>/.
if (ARCH STREQUAL "mips")
    add_subdirectory(arch/mips)
else ()
    message(FATAL_ERROR "No psp boot port for ARCH=${ARCH}")
endif ()
