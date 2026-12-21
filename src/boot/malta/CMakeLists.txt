# The `malta` boot tree is shared by the MIPS Malta ports.  The root carries
# no sources of its own: each architecture keeps its bring-up image and
# generic boot layer under arch/<arch>/.
if (ARCH STREQUAL "mips64")
    add_subdirectory(arch/mips64)
elseif (ARCH STREQUAL "mips")
    add_subdirectory(arch/mips)
else ()
    message(FATAL_ERROR "No malta boot port for ARCH=${ARCH}")
endif ()
