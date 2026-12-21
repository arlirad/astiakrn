# The `pc` boot tree is shared by the x86 PC ports.  The root carries no
# sources of its own: each architecture keeps its boot entries and handoff
# under arch/<arch>/.
if (ARCH STREQUAL "x86_64")
    add_subdirectory(arch/x86_64)
elseif (ARCH STREQUAL "i686")
    add_subdirectory(arch/i686)
else ()
    message(FATAL_ERROR "No pc boot port for ARCH=${ARCH}")
endif ()
