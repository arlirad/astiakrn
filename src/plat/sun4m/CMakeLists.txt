# The `sun4m` platform is the SPARCstation-5 (SPARC V8) machine.  The platform
# root carries no sources of its own: the arch glue lives under arch/<arch>/.
if (ARCH STREQUAL "sparc")
    add_subdirectory(arch/sparc)
else ()
    message(FATAL_ERROR "No sun4m platform port for ARCH=${ARCH}")
endif ()
