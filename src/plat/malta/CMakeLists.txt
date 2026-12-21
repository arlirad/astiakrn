# The `malta` platform is shared by the MIPS Malta ports.  The platform root
# carries no sources of its own: each architecture keeps its board constants,
# console and interrupt glue under arch/<arch>/.
if (ARCH STREQUAL "mips64")
    add_subdirectory(arch/mips64)
elseif (ARCH STREQUAL "mips")
    add_subdirectory(arch/mips)
else ()
    message(FATAL_ERROR "No malta platform port for ARCH=${ARCH}")
endif ()
