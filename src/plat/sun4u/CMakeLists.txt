# The `sun4u` platform is the SPARC V9 (UltraSPARC) machine.  The platform
# root carries no sources of its own: the arch glue lives under arch/<arch>/.
if (ARCH STREQUAL "sparc64")
    add_subdirectory(arch/sparc64)
else ()
    message(FATAL_ERROR "No sun4u platform port for ARCH=${ARCH}")
endif ()
