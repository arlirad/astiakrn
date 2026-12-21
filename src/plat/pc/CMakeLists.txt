# The `pc` platform is shared by the x86 PC ports.  The platform root carries
# no sources of its own: each architecture keeps its board constants and
# firmware accessors under arch/<arch>/.
if (ARCH STREQUAL "x86_64")
    add_subdirectory(arch/x86_64)
elseif (ARCH STREQUAL "i686")
    add_subdirectory(arch/i686)
else ()
    message(FATAL_ERROR "No pc platform port for ARCH=${ARCH}")
endif ()
